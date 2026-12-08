#include "portal.h"
#include "config.h"
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>

static Preferences store;
static WebServer web(80);
static DNSServer dns;

static String ssid, pass;               // red guardada
static String newSsid, newPass;         // red recien escrita en la web (se guarda solo si conecta)
static uint32_t newAt = 0;
static String options;                  // redes encontradas (<option>)
static char apSsid[24] = "", apPass[12] = "";
static char status[28] = "";
static volatile bool active = false, retryReq = false;
static bool manualOpen = false;
static uint32_t lastRetry = 0;

bool portal_active() { return active; }
const char *portal_ssid() { return apSsid; }
const char *portal_pass() { return apPass; }
const char *portal_status() { return status; }
void portal_retry() { retryReq = true; }

static String esc(const String &s) {     // los nombres de red vienen de afuera: escapar siempre
  String o;
  for (char c : s) {
    if (c == '&') o += F("&amp;");
    else if (c == '<') o += F("&lt;");
    else if (c == '>') o += F("&gt;");
    else if (c == '"') o += F("&quot;");
    else if (c == '\'') o += F("&#39;");
    else o += c;
  }
  return o;
}

static void scan() {
  options = "";
  int n = WiFi.scanNetworks();
  for (int i = 0; i < n && i < 20; i++) {
    String name = WiFi.SSID(i);
    if (!name.length()) continue;
    String opt = "<option value=\"" + esc(name) + "\">";
    if (options.indexOf(opt) < 0) options += opt;
  }
  WiFi.scanDelete();
}

static String page(const String &body) {
  return String(F("<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
                  "<title>Clawdpad</title><style>body{font-family:system-ui,sans-serif;background:#101010;color:#e8e8e8;"
                  "max-width:360px;margin:24px auto;padding:0 16px}h1{color:#d97757;font-size:22px}label{display:block;margin:14px 0 4px;color:#aaa}"
                  "input,button{width:100%;box-sizing:border-box;font-size:17px;padding:10px;border-radius:8px;border:1px solid #484848;"
                  "background:#1c1c1c;color:#e8e8e8}button{margin-top:20px;background:#d97757;color:#101010;border:0;font-weight:600}"
                  "a{color:#d97757}</style><h1>Clawdpad</h1>")) + body;
}

static void handleRoot() {
  char host[64];
  getServer(host, sizeof(host));
  String b = F("<form method=post action=/save><label>WiFi network</label><input name=s list=nets required maxlength=32 autocomplete=off value=\"");
  b += esc(ssid);
  b += F("\"><datalist id=nets>");
  b += options;
  b += F("</datalist><label>Password (empty = keep current)</label><input name=p type=password maxlength=64>"
         "<label>Server IP (optional)</label><input name=h maxlength=63 value=\"");
  b += esc(host);
  b += F("\"><button>Save and connect</button></form><p><a href=/scan>Scan again</a></p>");
  web.send(200, "text/html", page(b));
}

static void handleSave() {
  String s = web.arg("s"), p = web.arg("p"), h = web.arg("h");
  s.trim();
  h.trim();
  if (!s.length() || s.length() > 32 || p.length() > 64 || h.length() > 63) {
    web.send(400, "text/html", page(F("<p>Invalid data. <a href=/>Back</a></p>")));
    return;
  }
  char cur[64];
  getServer(cur, sizeof(cur));
  if (h.length() && h != cur) setServer(h.c_str());
  newSsid = s;
  newPass = (!p.length() && s == ssid) ? pass : p;
  newAt = millis();
  web.send(200, "text/html", page("<p>Connecting to <b>" + esc(s) + "</b>…</p><p>Check the remote's screen. If it fails, "
                                  "this WiFi network will show up again.</p>"));
}

static void setupRoutes() {
  static bool done = false;
  if (done) return;
  done = true;
  web.on("/", HTTP_GET, handleRoot);
  web.on("/save", HTTP_POST, handleSave);
  web.on("/scan", HTTP_GET, []() {
    scan();
    web.sendHeader("Location", "/");
    web.send(302, "text/plain", "");
  });
  web.onNotFound([]() {                  // portal cautivo: cualquier direccion lleva al formulario
    web.sendHeader("Location", "http://192.168.4.1/");
    web.send(302, "text/plain", "");
  });
}

void wifi_begin() {
  store.begin("cremote-wifi", false);
  ssid = store.getString("ssid", WIFI_SSID);   // config.h es solo el valor inicial
  pass = store.getString("pass", WIFI_PASS);
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  if (ssid.length()) WiFi.begin(ssid.c_str(), pass.c_str());
  else portal_start(false);              // primer arranque: sin red guardada
}

void portal_start(bool manual) {
  manualOpen = manual;
  WiFi.setAutoReconnect(false);           // buscar la red sin parar haria inestable el AP
  WiFi.disconnect();
  WiFi.mode(WIFI_AP_STA);
  scan();

  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(apSsid, sizeof(apSsid), "Clawdpad-%02X%02X", mac[4], mac[5]);
  String saved = store.getString("ap", "");
  if (saved.length() != 8) {              // clave al azar, una sola vez (se ve en la pantalla)
    char k[9];
    snprintf(k, sizeof(k), "%08lu", (unsigned long)(esp_random() % 100000000UL));
    saved = k;
    store.putString("ap", saved);
  }
  strlcpy(apPass, saved.c_str(), sizeof(apPass));

  WiFi.softAP(apSsid, apPass);
  dns.start(53, "*", WiFi.softAPIP());
  setupRoutes();
  web.begin();
  newAt = 0;
  retryReq = false;
  lastRetry = millis();
  active = true;
}

static void portal_stop() {
  web.stop();
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  active = false;
}

static bool waitConnected(uint32_t ms) {
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    if (WiFi.status() == WL_CONNECTED) return true;
    if (active) { dns.processNextRequest(); web.handleClient(); }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  return false;
}

void portal_loop() {
  dns.processNextRequest();
  web.handleClient();

  if (newAt && millis() - newAt > 1500) {          // dar tiempo a que el telefono reciba la respuesta
    newAt = 0;
    portal_stop();
    WiFi.begin(newSsid.c_str(), newPass.c_str());
    if (waitConnected(20000)) {
      ssid = newSsid;
      pass = newPass;
      store.putString("ssid", ssid);
      store.putString("pass", pass);
      status[0] = 0;
    } else {                                        // se conserva la red anterior
      portal_start(false);
      strlcpy(status, "Could not connect", sizeof(status));
    }
    return;
  }

  // reintentar la red guardada: a pedido, o cada tanto si nadie esta usando el AP
  uint32_t every = manualOpen ? 300000 : 60000;
  if (ssid.length() && (retryReq || (!WiFi.softAPgetStationNum() && millis() - lastRetry > every))) {
    retryReq = false;
    strlcpy(status, "Trying saved network...", sizeof(status));
    WiFi.begin(ssid.c_str(), pass.c_str());
    if (waitConnected(10000)) {
      portal_stop();
      status[0] = 0;
    } else {
      WiFi.disconnect();
      strlcpy(status, "Saved network not found", sizeof(status));
    }
    lastRetry = millis();
  }
  vTaskDelay(pdMS_TO_TICKS(5));
}
