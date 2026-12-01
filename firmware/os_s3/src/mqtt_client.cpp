// ======================================================================
//  mqtt_client.cpp - MQTT de S3-OS (en su propia tarea de FreeRTOS)
// ======================================================================
// Con WiFi y MQTT activado (Red > MQTT o el portal web) se conecta al broker y:
//   publica  <base>/status   "online" / "offline" (retenido, con last will)
//            <base>/state    JSON cada 60 s: version, uptime, heap, RSSI, IP, switches, sensores BLE
//            <base>/sw/N     "ON"/"OFF" cuando cambia un switch (N = 1..4)
//            <base>/log      cada evento del registro
//            <base>/resp     respuesta de un comando
//   escucha  <base>/cmd      comandos de consola (los mismos del monitor serie: status, ip, scan...)
//            <base>/sw/N/set "ON" / "OFF" / "TOGGLE"
// Corre en una tarea aparte para seguir funcionando aunque estes dentro de cualquier modo.
// PubSubClient no es seguro entre tareas: lo que publican otras partes del firmware pasa por una cola.

#include "os_s3.h"
#include <PubSubClient.h>

MqttCfg mqttCfg = {};
static WiFiClient     mqNet;
static PubSubClient   mq(mqNet);
static TaskHandle_t   mqTask = nullptr;
static QueueHandle_t  mqQueue = nullptr;
static std::atomic<uint32_t> mqIn{0}, mqOut{0};
static std::atomic<bool>     mqUp{false};

struct MqEvent { char sub[16]; char payload[112]; };

void mqttSave() {
  Preferences p;
  p.begin("mqtt", false);
  p.putBool("en", mqttCfg.en);
  p.putString("host", mqttCfg.host);
  p.putUShort("port", mqttCfg.port);
  p.putString("user", mqttCfg.user);
  p.putString("pass", mqttCfg.pass);
  p.putString("base", mqttCfg.base);
  p.end();
  if (mq.connected()) mq.disconnect();         // la tarea reconecta con la config nueva
}

static void mqttLoad() {
  Preferences p;
  p.begin("mqtt", true);
  mqttCfg.en = p.getBool("en", false);
  snprintf(mqttCfg.host, sizeof mqttCfg.host, "%s", p.getString("host", "").c_str());
  mqttCfg.port = p.getUShort("port", 1883);
  snprintf(mqttCfg.user, sizeof mqttCfg.user, "%s", p.getString("user", "").c_str());
  snprintf(mqttCfg.pass, sizeof mqttCfg.pass, "%s", p.getString("pass", "").c_str());
  String b = p.getString("base", "");
  p.end();
  if (b.length()) snprintf(mqttCfg.base, sizeof mqttCfg.base, "%s", b.c_str());
  else snprintf(mqttCfg.base, sizeof mqttCfg.base, "s3os/%s", devName);
}

bool mqttConnected() { return mqUp.load(); }
void mqttStats(uint32_t* in, uint32_t* out) { *in = mqIn.load(); *out = mqOut.load(); }

void mqttPublishEvent(const char* sub, const char* payload) {
  if (!mqQueue || !mqUp.load()) return;
  MqEvent e;
  snprintf(e.sub, sizeof e.sub, "%s", sub);
  snprintf(e.payload, sizeof e.payload, "%s", payload);
  xQueueSend(mqQueue, &e, 0);
}

static String topic(const char* sub) { return String(mqttCfg.base) + "/" + sub; }

static void pub(const char* sub, const String &payload, bool retain = false) {
  if (mq.publish(topic(sub).c_str(), payload.c_str(), retain)) mqOut++;
}

// Junta la salida de un comando y la publica entera en <base>/resp
class MqttPrint : public Print {
 public:
  String buf;
  size_t write(uint8_t c) override { if (buf.length() < 1800) buf += (char)c; return 1; }
};

static void onMessage(char* t, byte* payload, unsigned int len) {
  mqIn++;
  String tp(t);
  String msg;
  msg.reserve(len + 1);
  for (unsigned i = 0; i < len; i++) msg += (char)payload[i];
  String base = String(mqttCfg.base) + "/";
  if (!tp.startsWith(base)) return;
  String sub = tp.substring(base.length());
  if (sub == "cmd") {
    MqttPrint out;
    cmdExec(msg.c_str(), out);
    pub("resp", out.buf.length() ? out.buf : String("ok"));
  } else if (sub.startsWith("sw/") && sub.endsWith("/set")) {
    int k = sub.substring(3, sub.length() - 4).toInt() - 1;
    if (k >= 0 && k < itemsCount()) {
      msg.toUpperCase();
      bool on = msg == "ON" || msg == "1" || (msg == "TOGGLE" && !items[k].on);
      if (msg == "ON" || msg == "OFF" || msg == "1" || msg == "0" || msg == "TOGGLE") setSwitch(k, on);
    }
  }
}

static String stateJson() {
  JsonDocument d;
  d["ver"] = osVersionStr();
  d["name"] = devName;
  d["uptime"] = millis() / 1000;
  d["heap"] = ESP.getFreeHeap();
  d["rssi"] = WiFi.RSSI();
  d["ip"] = WiFi.localIP().toString();
  JsonArray sw = d["sw"].to<JsonArray>();
  for (uint8_t i = 0; i < itemsCount(); i++) sw.add(items[i].on ? 1 : 0);
  JsonArray se = d["sensors"].to<JsonArray>();
  for (uint8_t i = 0; i < bleSensCount; i++) {
    const BleSensor &s = bleSens[i];
    if (millis() - s.lastSeen > 300000) continue;               // solo los vistos en 5 min
    JsonObject o = se.add<JsonObject>();
    o["mac"] = s.mac;
    if (s.name[0]) o["name"] = s.name;
    if (!isnan(s.temp)) o["temp"] = roundf(s.temp * 10) / 10;
    if (!isnan(s.hum)) o["hum"] = roundf(s.hum * 10) / 10;
    if (s.batt >= 0) o["batt"] = s.batt;
  }
  String out;
  serializeJson(d, out);
  return out;
}

static void mqttTaskFn(void*) {
  uint32_t tTry = 0, tState = 0;
  for (;;) {
    if (!mqttCfg.en || !mqttCfg.host[0] || WiFi.status() != WL_CONNECTED) {
      if (mq.connected()) mq.disconnect();
      mqUp = false;
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    if (!mq.connected()) {
      if (mqUp.load()) { mqUp = false; logEvent("MQTT desconectado"); }
      if (millis() - tTry > 10000 || !tTry) {
        tTry = millis();
        mq.setServer(mqttCfg.host, mqttCfg.port);
        mq.setBufferSize(2048);
        mq.setCallback(onMessage);
        uint8_t mac[6];
        WiFi.macAddress(mac);
        char id[24];
        snprintf(id, sizeof id, "s3os-%02x%02x%02x", mac[3], mac[4], mac[5]);
        String will = topic("status");
        bool ok = mqttCfg.user[0]
          ? mq.connect(id, mqttCfg.user, mqttCfg.pass, will.c_str(), 0, true, "offline")
          : mq.connect(id, will.c_str(), 0, true, "offline");
        if (ok) {
          mqUp = true;
          pub("status", "online", true);
          mq.subscribe(topic("cmd").c_str());
          mq.subscribe(topic("sw/+/set").c_str());
          tState = 0;
          logEvent("MQTT conectado a %s:%u (%s)", mqttCfg.host, mqttCfg.port, mqttCfg.base);
        } else {
          Serial.printf("MQTT: no conecto a %s:%u (estado %d)\n", mqttCfg.host, mqttCfg.port, mq.state());
        }
      }
    } else {
      mq.loop();
      MqEvent e;
      while (xQueueReceive(mqQueue, &e, 0) == pdTRUE) pub(e.sub, e.payload, strncmp(e.sub, "sw/", 3) == 0);
      if (!tState || millis() - tState > 60000) { tState = millis(); pub("state", stateJson()); }
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

void mqttBegin() {
  mqttLoad();
  if (!mqQueue) mqQueue = xQueueCreate(16, sizeof(MqEvent));
  if (!mqTask) xTaskCreatePinnedToCore(mqttTaskFn, "mqtt", 6144, nullptr, 1, &mqTask, 1);
}
