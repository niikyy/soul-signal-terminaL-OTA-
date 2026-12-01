// ======================================================================
//  net_tools.cpp - ARP, ping y ESP-NOW para las herramientas de red de S3-OS
// ======================================================================
// En un .cpp porque usa callbacks y estructuras de ESP-IDF/lwIP que no conviene pasar por el
// generador de prototipos de los .ino. La interfaz (funciones net*) esta en os_s3.h.

#include "os_s3.h"
#include "lwip/etharp.h"
#include "lwip/tcpip.h"
#include "lwip/priv/tcpip_priv.h"          // tcpip_api_call(): ejecutar codigo dentro del hilo de lwIP
#include "lwip/netif.h"
#include "ping/ping_sock.h"
#include "esp_now.h"
#include "freertos/queue.h"

// ---------------- ARP ----------------
// Las funciones de lwIP no se pueden llamar desde cualquier tarea: tcpip_api_call() las ejecuta
// dentro del hilo de lwIP y espera el resultado.
struct ArpCall {
  struct tcpip_api_call_data base;
  uint32_t ip;
  bool     lookup;
  bool     found;
  uint8_t  mac[6];
};

static err_t arpFn(struct tcpip_api_call_data* d) {
  ArpCall* c = (ArpCall*)d;
  struct netif* nif = netif_default;
  if (!nif) return ERR_IF;
  ip4_addr_t a;
  a.addr = c->ip;
  if (!c->lookup) return etharp_request(nif, &a);
  struct eth_addr* e = nullptr;
  const ip4_addr_t* ipr = nullptr;
  if (etharp_find_addr(nif, &a, &e, &ipr) >= 0 && e) {
    memcpy(c->mac, e->addr, 6);
    c->found = true;
  }
  return ERR_OK;
}

bool netArpProbe(uint32_t ip) {
  ArpCall c = {};
  c.ip = ip;
  return tcpip_api_call(arpFn, &c.base) == ERR_OK;
}

bool netArpLookup(uint32_t ip, uint8_t mac[6]) {
  ArpCall c = {};
  c.ip = ip;
  c.lookup = true;
  if (tcpip_api_call(arpFn, &c.base) != ERR_OK || !c.found) return false;
  memcpy(mac, c.mac, 6);
  return true;
}

// ---------------- Ping (ICMP, componente ping_sock de ESP-IDF) ----------------
static esp_ping_handle_t pingH = nullptr;
static QueueHandle_t     pingQ = nullptr;

static void pingOk(esp_ping_handle_t h, void* arg) {
  uint32_t gap = 0;
  esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &gap, sizeof gap);
  int32_t v = (int32_t)gap;
  if (pingQ) xQueueSend(pingQ, &v, 0);
}

static void pingTimeout(esp_ping_handle_t h, void* arg) {
  int32_t v = -1;
  if (pingQ) xQueueSend(pingQ, &v, 0);
}

bool netPingStart(uint32_t ip, uint32_t intervalMs, uint32_t timeoutMs) {
  netPingStop();
  if (!pingQ) pingQ = xQueueCreate(32, sizeof(int32_t));
  xQueueReset(pingQ);
  esp_ping_config_t cfgp = ESP_PING_DEFAULT_CONFIG();
  cfgp.target_addr.type = IPADDR_TYPE_V4;
  cfgp.target_addr.u_addr.ip4.addr = ip;
  cfgp.count = ESP_PING_COUNT_INFINITE;
  cfgp.interval_ms = intervalMs;
  cfgp.timeout_ms = timeoutMs;
  esp_ping_callbacks_t cbs = {};
  cbs.on_ping_success = pingOk;
  cbs.on_ping_timeout = pingTimeout;
  if (esp_ping_new_session(&cfgp, &cbs, &pingH) != ESP_OK) { pingH = nullptr; return false; }
  return esp_ping_start(pingH) == ESP_OK;
}

void netPingStop() {
  if (!pingH) return;
  esp_ping_stop(pingH);
  esp_ping_delete_session(pingH);
  pingH = nullptr;
}

bool netPingPoll(int32_t* ms) {
  return pingQ && xQueueReceive(pingQ, ms, 0) == pdTRUE;
}

// ---------------- Detector de ataques deauth ----------------
// Un "ataque deauth" manda tramas de gestion falsas de desautenticacion (subtipo 0xC0) o
// desasociacion (0xA0) para tirar a los clientes de una red. Aqui solo se CUENTAN (modo
// promiscuo, filtro de gestion): no se transmite nada. Funciona aun conectado a tu WiFi
// (escucha en el canal de tu router).
static portMUX_TYPE dMux = portMUX_INITIALIZER_UNLOCKED;
static DeauthStats  dStats = {};
static bool         dOn = false;

static void deauthCb(void* buf, wifi_promiscuous_pkt_type_t type) {
  if (type != WIFI_PKT_MGMT) return;
  const wifi_promiscuous_pkt_t* p = (const wifi_promiscuous_pkt_t*)buf;
  const uint8_t* f = p->payload;
  if (p->rx_ctrl.sig_len < 26) return;
  uint8_t fc = f[0];
  if (fc != 0xC0 && fc != 0xA0) return;
  portENTER_CRITICAL_ISR(&dMux);
  if (fc == 0xC0) dStats.deauth++; else dStats.disassoc++;
  memcpy(dStats.lastSrc, f + 10, 6);
  memcpy(dStats.lastBssid, f + 16, 6);
  dStats.lastReason = f[24] | (f[25] << 8);
  dStats.lastRssi = p->rx_ctrl.rssi;
  portEXIT_CRITICAL_ISR(&dMux);
}

bool netDeauthStart() {
  WiFi.mode(WIFI_STA);
  wifi_promiscuous_filter_t flt = {};
  flt.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT;
  esp_wifi_set_promiscuous_filter(&flt);
  esp_wifi_set_promiscuous_rx_cb(deauthCb);
  memset(&dStats, 0, sizeof dStats);
  dOn = esp_wifi_set_promiscuous(true) == ESP_OK;
  return dOn;
}

void netDeauthStop() {
  if (!dOn) return;
  esp_wifi_set_promiscuous(false);
  esp_wifi_set_promiscuous_rx_cb(nullptr);
  dOn = false;
}

void netDeauthTake(DeauthStats* out) {
  portENTER_CRITICAL(&dMux);
  *out = dStats;
  dStats.deauth = dStats.disassoc = 0;
  portEXIT_CRITICAL(&dMux);
}

// ---------------- ESP-NOW ----------------
static QueueHandle_t       enQ = nullptr;
static std::atomic<uint32_t> enOk{0}, enFail{0};
static bool                enOn = false;

static void enRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  if (!enQ || len <= 0) return;
  EnPacket p;
  memcpy(p.mac, info->src_addr, 6);
  p.rssi = info->rx_ctrl ? info->rx_ctrl->rssi : 0;
  p.len = (uint8_t)min(len, (int)sizeof(p.data));
  memcpy(p.data, data, p.len);
  xQueueSend(enQ, &p, 0);
}

static void enSent(const esp_now_send_info_t* tx, esp_now_send_status_t st) {
  if (st == ESP_NOW_SEND_SUCCESS) enOk.fetch_add(1); else enFail.fetch_add(1);
}

bool netEspNowBegin(uint8_t channel) {
  if (enOn) return true;
  WiFi.mode(WIFI_STA);
  if (WiFi.status() != WL_CONNECTED) esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  if (!enQ) enQ = xQueueCreate(12, sizeof(EnPacket));
  xQueueReset(enQ);
  if (esp_now_init() != ESP_OK) return false;
  esp_now_register_recv_cb(enRecv);
  esp_now_register_send_cb(enSent);
  esp_now_peer_info_t bc = {};                 // broadcast como "par" para poder enviarle
  memset(bc.peer_addr, 0xFF, 6);
  bc.channel = 0;                              // 0 = canal actual
  bc.ifidx = WIFI_IF_STA;
  esp_now_add_peer(&bc);
  enOk = 0; enFail = 0;
  enOn = true;
  return true;
}

void netEspNowEnd() {
  if (!enOn) return;
  esp_now_unregister_recv_cb();
  esp_now_unregister_send_cb();
  esp_now_deinit();
  enOn = false;
}

bool netEspNowSend(const uint8_t mac[6], const uint8_t* data, uint8_t len) {
  if (!enOn) return false;
  if (!esp_now_is_peer_exist(mac)) {           // unicast: hay que registrar el par primero
    esp_now_peer_info_t p = {};
    memcpy(p.peer_addr, mac, 6);
    p.channel = 0;
    p.ifidx = WIFI_IF_STA;
    if (esp_now_add_peer(&p) != ESP_OK) return false;
  }
  return esp_now_send(mac, data, len) == ESP_OK;
}

bool netEspNowRecv(EnPacket* out) {
  return enQ && xQueueReceive(enQ, out, 0) == pdTRUE;
}

void netEspNowSendStats(uint32_t* ok, uint32_t* fail) {
  *ok = enOk.load();
  *fail = enFail.load();
}
