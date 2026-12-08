/*
 * Clawdpad — control remoto para Claude Code
 * Placa: Waveshare ESP32-S3-LCD-1.47B
 *
 * Arduino IDE:
 *   Board: ESP32S3 Dev Module | Flash: 16MB | PSRAM: OPI PSRAM | USB CDC On Boot: Enabled
 *   Partition Scheme: "Huge APP (3MB No OTA/1MB SPIFFS)"
 *   Libreria necesaria: Adafruit GFX Library (la de Arduino Library Manager)
 *
 * Apagar/encender: mantener los 3 botones 1,5 s apaga (sueño profundo); mantener [ENTER] + [>] 5 s enciende.
 * Menu: mantener [ENTER] abre un menu horizontal (server/menu.json); [<]/[>] mueven, [ENTER] elige, [<] largo = atras.
 * Sin conexion: la placa busca el servidor sola; [ENTER] abre la lista de servidores o permite escribir la IP.
 * Sin WiFi (20 s): crea el AP "Clawdpad-XXXX" y una web en 192.168.4.1 para configurar la red.
 * Modo boot (para flashear): mantener [<] + [>] 10 s, sin [ENTER].
 * Primera vez: la pantalla muestra una clave; en la compu:  clawdpad_server.py --pair <clave>
 * Botones: [<] GPIO4   [ENTER] GPIO5   [>] GPIO6   (cada switch entre el GPIO y GND)
 *   - Normal:    [<] flecha arriba  [ENTER] Enter  [>] flecha abajo   ([<] largo = Esc)
 *   - Trabajando:[<] Esc (interrumpir)
 *   - Permiso:   [<] No (Esc)  [ENTER] Si (Enter)  [>] Si, siempre (tecla 2)
 */
#include <WiFi.h>
#include <WiFiUdp.h>
#include <Preferences.h>
#include "config.h"
#include "Display_ST7789.h"
#include "BAT_Driver.h"
#include "ui.h"
#include "portal.h"
#include "link.h"
#include <esp_sleep.h>
#include <driver/rtc_io.h>
#include <soc/rtc_cntl_reg.h>

// ───────── estado compartido entre la tarea de red y la interfaz ─────────
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static UiData net;                       // ultimo estado recibido del servidor
static volatile bool wifiUp = false;
static volatile uint32_t lastOkMs = 0;   // ultima respuesta correcta del servidor
static volatile uint32_t unpairedMs = 0; // el servidor respondio pero no tiene nuestra clave
static char pairKey[17] = "";

// cola de teclas/textos que el servidor debe inyectar en la compu (todo por WiFi, sin Bluetooth)
struct OutMsg { char kind; bool enter; char s[80]; };
static OutMsg outq[8];
static uint8_t outHead = 0, outCount = 0;

static void outPush(char kind, const char *s, bool enter) {
  portENTER_CRITICAL(&mux);
  if (outCount < 8) {
    OutMsg &m = outq[(outHead + outCount++) % 8];
    m.kind = kind; m.enter = enter; strlcpy(m.s, s, sizeof(m.s));
  }
  portEXIT_CRITICAL(&mux);
}
static bool outPop(OutMsg &m) {
  bool ok = false;
  portENTER_CRITICAL(&mux);
  if (outCount) { m = outq[outHead]; outHead = (outHead + 1) % 8; outCount--; ok = true; }
  portEXIT_CRITICAL(&mux);
  return ok;
}
static void sendKey(const char *name) { outPush('k', name, false); }
static void sendText(const char *text) { outPush('t', text, true); }

// ───────── direccion del servidor (guardada en la memoria de la placa) ─────────
#define DISCOVERY_PORT 8766
#define MAX_FOUND 6
struct Found { char ip[16]; char name[24]; };
static char serverHost[64] = SERVER_HOST;      // SERVER_HOST de config.h es solo el valor inicial
static Preferences prefs;
static Found found[MAX_FOUND];
static volatile uint8_t nFound = 0;
static volatile bool scanNow = false, scanning = false;
static volatile bool choosing = false;         // eligiendo a mano: no cambiar de servidor solo
static volatile bool wifiSetupReq = false;     // abrir la configuracion de WiFi
static volatile bool shuttingDown = false;

void getServer(char *out, size_t n) {
  portENTER_CRITICAL(&mux);
  strlcpy(out, serverHost, n);
  portEXIT_CRITICAL(&mux);
}

void setServer(const char *host) {
  portENTER_CRITICAL(&mux);
  strlcpy(serverHost, host, sizeof(serverHost));
  outCount = 0;                                 // no mandar teclas viejas al servidor nuevo
  portEXIT_CRITICAL(&mux);
  lastOkMs = 0;
  prefs.putString("host", host);
}

static void scanServers() {                     // pregunta por broadcast quien tiene el servidor
  scanning = true;
  static Found tmp[MAX_FOUND];
  int n = 0;
  WiFiUDP udp;
  if (udp.begin(DISCOVERY_PORT)) {
    const IPAddress targets[2] = {WiFi.broadcastIP(), IPAddress(255, 255, 255, 255)};
    for (const IPAddress &to : targets) {
      udp.beginPacket(to, DISCOVERY_PORT);
      udp.print("CLAWDPAD?");
      udp.endPacket();
    }
    uint32_t t0 = millis();
    while (millis() - t0 < 700) {
      if (udp.parsePacket() > 0) {
        char buf[64];
        int len = udp.read(buf, sizeof(buf) - 1);
        buf[len > 0 ? len : 0] = 0;
        int port = 0;
        char name[24] = "";
        if (sscanf(buf, "CLAWDPAD %d %23s", &port, name) == 2 && port == SERVER_PORT && n < MAX_FOUND) {
          String ip = udp.remoteIP().toString();
          bool dup = false;
          for (int i = 0; i < n; i++) if (ip == tmp[i].ip) dup = true;
          if (!dup) {
            strlcpy(tmp[n].ip, ip.c_str(), sizeof(tmp[n].ip));
            strlcpy(tmp[n].name, name, sizeof(tmp[n].name));
            n++;
          }
        }
      }
      vTaskDelay(pdMS_TO_TICKS(20));
    }
    udp.stop();
  }
  portENTER_CRITICAL(&mux);
  memcpy(found, tmp, sizeof(Found) * n);
  nFound = n;
  portEXIT_CRITICAL(&mux);
  scanning = false;
}

// ───────── lectura del estado (formato de lineas "X valor") ─────────
static void parseState(const String &body) {
  UiData t;
  t.mode = UI_IDLE;
  int h = 0, pos = 0;
  while (pos < (int)body.length()) {
    int nl = body.indexOf('\n', pos);
    if (nl < 0) nl = body.length();
    String line = body.substring(pos, nl);
    pos = nl + 1;
    if (line.length() < 1) continue;
    char tag = line[0];
    String v = line.length() > 2 ? line.substring(2) : "";
    switch (tag) {
      case 'S':
        t.mode = v == "working" ? UI_WORKING : v == "permission" ? UI_PERMISSION : v == "done" ? UI_DONE : UI_IDLE;
        break;
      case 'E': t.elapsed = v.toInt(); break;
      case 'A': t.age = v.toInt(); break;
      case 'T': strlcpy(t.tool, v.c_str(), sizeof(t.tool)); break;
      case 'D': strlcpy(t.detail, v.c_str(), sizeof(t.detail)); break;
      case 'M': strlcpy(t.msg, v.c_str(), sizeof(t.msg)); break;
      case 'P': strlcpy(t.prompt, v.c_str(), sizeof(t.prompt)); break;
      case 'X': t.xstat = v == "run" ? 'r' : v == "ok" ? 'o' : v == "err" ? 'e' : 'n'; break;
      case 'Y': strlcpy(t.xtitle, v.c_str(), sizeof(t.xtitle)); break;
      case 'O': if (t.nout < OUT_MAX_LINES) strlcpy(t.out[t.nout++], v.c_str(), sizeof(t.out[0])); break;
      case 'H': if (h < 2) strlcpy(t.hist[h++], v.c_str(), sizeof(t.hist[0])); break;
    }
  }
  portENTER_CRITICAL(&mux);
  net = t;
  portEXIT_CRITICAL(&mux);
  lastOkMs = millis();
}


// ───────────────────────── menu (viene de server/menu.json) ─────────────────────────
#define MAX_NODES 128
struct Node { uint8_t id, parent; char kind; char label[24]; char arg[72]; };
static Node nodes[MAX_NODES];
static uint8_t nNodes = 0;
static char menuVer[12] = "";
static volatile uint32_t menuGen = 0;      // sube cada vez que llega un menu nuevo
static volatile uint32_t menuFetches = 0;  // sube en cada descarga correcta, haya cambios o no
static volatile bool wantMenu = true;      // pedir el menu al servidor
static volatile int pendingRun = 0;        // id de la accion a ejecutar en la compu
static volatile bool runAck = false;       // el servidor ya empezo/termino la accion
static volatile bool runFailed = false;    // no se pudo hablar con el servidor

static bool fetchMenu(const char *host) {
  String body;
  if (link_request(host, SERVER_PORT, "GET", "/menu", "", &body, 1500) != LINK_OK) return false;
  static Node tmp[MAX_NODES];
  int n = 0, pos = 0;
  char ver[12] = "";
  while (pos < (int)body.length() && n < MAX_NODES) {
    int nl = body.indexOf('\n', pos);
    if (nl < 0) nl = body.length();
    String line = body.substring(pos, nl);
    pos = nl + 1;
    if (line.startsWith("V ")) { strlcpy(ver, line.c_str() + 2, sizeof(ver)); continue; }
    if (!line.startsWith("N ")) continue;
    int p1 = line.indexOf('|', 2), p2 = line.indexOf('|', p1 + 1), p3 = line.indexOf('|', p2 + 1), p4 = line.indexOf('|', p3 + 1);
    if (p1 < 0 || p2 < 0 || p3 < 0 || p4 < 0) continue;
    Node &nd = tmp[n++];
    nd.id = line.substring(2, p1).toInt();
    nd.parent = line.substring(p1 + 1, p2).toInt();
    nd.kind = line[p2 + 1];
    strlcpy(nd.label, line.substring(p3 + 1, p4).c_str(), sizeof(nd.label));
    strlcpy(nd.arg, line.substring(p4 + 1).c_str(), sizeof(nd.arg));
  }
  if (n == nNodes && !strcmp(ver, menuVer)) { menuFetches++; return true; }   // sin cambios: no moverte de donde estas
  portENTER_CRITICAL(&mux);
  memcpy(nodes, tmp, sizeof(Node) * n);
  nNodes = n;
  strlcpy(menuVer, ver, sizeof(menuVer));
  menuGen++;
  menuFetches++;
  portEXIT_CRITICAL(&mux);
  return true;
}

static void netTask(void *) {
  wifi_begin();
  // la clave se genera una vez, con el WiFi encendido (el generador de azar usa la radio)
  String k = prefs.getString("key", "");
  if (k.length() != 16) {
    char fresh[17];
    link_new_key(fresh);
    k = fresh;
    prefs.putString("key", k);
  }
  strlcpy(pairKey, k.c_str(), sizeof(pairKey));
  link_init(pairKey);
  uint32_t downSince = millis();
  for (;;) {
    if (shuttingDown) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
    if (wifiSetupReq) {
      wifiSetupReq = false;
      if (!portal_active()) portal_start(true);
    }
    if (portal_active()) {
      wifiUp = false;
      portal_loop();
      downSince = 0;
      continue;
    }
    if (WiFi.status() != WL_CONNECTED) {
      wifiUp = false;
      if (!downSince) downSince = millis();
      else if (millis() - downSince > WIFI_PORTAL_AFTER_MS) portal_start(false);
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
    }
    downSince = 0;
    wifiUp = true;

    // sin respuesta del servidor: buscarlo en la red
    static uint32_t offlineSince = 0, lastScan = 0;
    bool online = lastOkMs && millis() - lastOkMs < 3000;
    if (online) offlineSince = 0;
    else if (!offlineSince) offlineSince = millis();
    if (scanNow || (!online && millis() - offlineSince > 2500 && millis() - lastScan > 5000)) {
      scanNow = false;
      scanServers();
      lastScan = millis();
      if (!online && !choosing && nFound == 1) {     // hay uno solo: conectarse sin preguntar
        char cur[64];
        getServer(cur, sizeof(cur));
        if (strcmp(cur, found[0].ip)) setServer(found[0].ip);
      }
    }
    char host[64];
    getServer(host, sizeof(host));

    OutMsg m;
    while (outPop(m)) {                             // enviar al servidor las teclas/textos pendientes
      if (m.kind == 'k') {
        char path[32];
        snprintf(path, sizeof(path), "/key?k=%s", m.s);
        link_request(host, SERVER_PORT, "POST", path);
      } else {
        link_request(host, SERVER_PORT, "POST", m.enter ? "/type?enter=1" : "/type?enter=0", m.s);
      }
    }
    int run = pendingRun;
    bool ranNow = false;
    if (run) {                                      // ejecutar una accion del menu en la compu
      char path[40], ver[12];
      portENTER_CRITICAL(&mux);
      strlcpy(ver, menuVer, sizeof(ver));
      portEXIT_CRITICAL(&mux);
      snprintf(path, sizeof(path), "/run?id=%d&v=%s", run, ver);
      if (link_request(host, SERVER_PORT, "POST", path) != LINK_OK) runFailed = true;
      pendingRun = 0;
      ranNow = true;
    }
    String state;
    LinkResult r = link_request(host, SERVER_PORT, "GET", "/state", "", &state);
    if (r == LINK_OK) { parseState(state); unpairedMs = 0; }
    else if (r == LINK_UNPAIRED) { unpairedMs = millis() | 1; lastOkMs = 0; }
    if (ranNow) runAck = true;                      // el estado de arriba ya es posterior a la orden
    if (wantMenu && fetchMenu(host)) wantMenu = false;
    for (int i = 0; i < 6 && !outCount; i++) vTaskDelay(pdMS_TO_TICKS(50));   // atender teclas sin esperar al proximo ciclo
  }
}


// ───────── apagado / encendido por software (sueño profundo) ─────────
static const uint64_t WAKE_MASK = (1ULL << PIN_BTN_LEFT) | (1ULL << PIN_BTN_ENTER) | (1ULL << PIN_BTN_RIGHT);

static bool anyButtonDown() {
  return !digitalRead(PIN_BTN_LEFT) || !digitalRead(PIN_BTN_ENTER) || !digitalRead(PIN_BTN_RIGHT);
}

static void enterSleep() {
  uint32_t t0 = millis(), upSince = 0;
  while (millis() - t0 < 6000) {                         // esperar a que sueltes todo (si no, despertaria al instante)
    if (anyButtonDown()) upSince = 0;
    else if (!upSince) upSince = millis();
    if (upSince && millis() - upSince > 150) break;
    delay(10);
  }
  const int pins[3] = {PIN_BTN_LEFT, PIN_BTN_ENTER, PIN_BTN_RIGHT};
  for (int pin : pins) { rtc_gpio_pullup_en((gpio_num_t)pin); rtc_gpio_pulldown_dis((gpio_num_t)pin); }
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);   // mantener los pull-up durante el sueño
  esp_sleep_enable_ext1_wakeup_io(WAKE_MASK, ESP_EXT1_WAKEUP_ANY_LOW);
  esp_deep_sleep_start();
}

static void powerOff() {
  shuttingDown = true;
  ui_goodbye();
  delay(1100);
  Set_Backlight(0);
  LCD_WriteCommand(0x28);                                // pantalla apagada
  LCD_WriteCommand(0x10);                                // controlador en reposo
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  enterSleep();
}

static void enterBootloader() {                          // reiniciar en modo descarga (como el boton BOOT)
  shuttingDown = true;
  ui_bootmode();
  delay(800);
  REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
  esp_restart();
}

// ───────── botones ─────────
struct Btn {
  uint8_t pin;
  bool down = false, longDone = false;
  uint32_t changedAt = 0, downAt = 0, repeatAt = 0;
};
static Btn btns[3] = {{PIN_BTN_LEFT}, {PIN_BTN_ENTER}, {PIN_BTN_RIGHT}};
static uint8_t pressedMask = 0;
static uint32_t pressedUntil = 0, lastActivity = 0;
static UiMode curMode = UI_OFFLINE;



// ───────────────────────── navegacion del menu ─────────────────────────
enum Screen : uint8_t { SC_MAIN, SC_MENU, SC_RESULT, SC_SERVER, SC_IP };
static Screen screen = SC_MAIN;
static uint8_t curParent = 0, lvl[MENU_MAX_ITEMS], lvlN = 0, sel = 0, resScroll = 0;
static uint32_t seenGen = 0;
static char resTitle[24] = "";
// camino abierto (por nombre), para quedarte en el mismo submenu cuando el menu cambia
static char path[6][24];
static uint8_t depth = 0;
// "Refresh": volver a buscar los skills instalados en la compu
static uint32_t refreshAt = 0, refreshMark = 0;    // refreshAt != 0: esperando respuesta
static char refreshNote[30] = "";

static void buildLevel() {
  lvlN = 0;
  portENTER_CRITICAL(&mux);
  for (int i = 0; i < nNodes && lvlN < MENU_MAX_ITEMS; i++)
    if (nodes[i].parent == curParent) lvl[lvlN++] = i;
  portEXIT_CRITICAL(&mux);
  if (sel >= lvlN) sel = 0;
}

static void menuOpen() {
  screen = SC_MENU;
  curParent = 0;
  sel = 0;
  depth = 0;
  refreshAt = 0;
  refreshNote[0] = 0;
  wantMenu = true;                                  // refrescar por si cambiaste menu.json
  buildLevel();
}

static void menuBack() {
  if (curParent == 0) { screen = SC_MAIN; return; }
  uint8_t id = curParent;
  if (depth) depth--;
  refreshNote[0] = 0;
  portENTER_CRITICAL(&mux);
  for (int i = 0; i < nNodes; i++) if (nodes[i].id == id) { curParent = nodes[i].parent; break; }
  portEXIT_CRITICAL(&mux);
  buildLevel();
  for (int j = 0; j < lvlN; j++) if (nodes[lvl[j]].id == id) sel = j;
}


static void menuSelect() {
  if (!lvlN) return;
  Node nd;
  portENTER_CRITICAL(&mux);
  nd = nodes[lvl[sel]];
  portEXIT_CRITICAL(&mux);
  if (nd.kind == 'm') {
    if (depth < 6) strlcpy(path[depth++], nd.label, sizeof(path[0]));
    curParent = nd.id;
    sel = 0;
    refreshNote[0] = 0;
    buildLevel();
  }
  else if (nd.kind == 'u') {                        // pedir de nuevo el menu: el servidor rebusca los skills
    refreshMark = menuFetches;
    refreshAt = millis() | 1;
    refreshNote[0] = 0;
    wantMenu = true;
  }
  else if (nd.kind == 'k') { sendKey(nd.arg); screen = SC_MAIN; }
  else if (nd.kind == 't') { sendText(nd.arg); screen = SC_MAIN; }
  else if (nd.kind == 'r') {                        // se ejecuta en la compu; el resultado vuelve en /state
    strlcpy(resTitle, nd.label, sizeof(resTitle));
    resScroll = 0;
    runAck = false;
    runFailed = false;
    pendingRun = nd.id;
    screen = SC_RESULT;
  }
}

static void menuKey(int i) {
  if (i == 1) { menuSelect(); return; }
  if (!lvlN) return;
  refreshNote[0] = 0;
  sel = i == 0 ? (sel + lvlN - 1) % lvlN : (sel + 1) % lvlN;
}

static void reopenPath() {                          // tras un menu nuevo: volver al mismo submenu
  uint8_t parent = 0, d = 0;
  portENTER_CRITICAL(&mux);
  for (; d < depth; d++) {
    int found = -1;
    for (int i = 0; i < nNodes; i++)
      if (nodes[i].parent == parent && nodes[i].kind == 'm' && !strcmp(nodes[i].label, path[d])) { found = i; break; }
    if (found < 0) break;
    parent = nodes[found].id;
  }
  portEXIT_CRITICAL(&mux);
  depth = d;
  curParent = parent;
  sel = 0;
  buildLevel();
}

static int countSkills() {                          // textos en este nivel y en los submenus de plugins
  int n = 0;
  portENTER_CRITICAL(&mux);
  for (int i = 0; i < nNodes; i++) {
    if (nodes[i].kind != 't') continue;
    uint8_t p = nodes[i].parent;
    if (p != curParent)
      for (int j = 0; j < nNodes; j++) if (nodes[j].id == p) { p = nodes[j].parent; break; }
    if (p == curParent) n++;
  }
  portEXIT_CRITICAL(&mux);
  return n;
}

static void fillMenuView(MenuView &m) {
  m = MenuView();
  // migas de pan: Menu > A > B
  const char *chain[6];
  int depth = 0;
  portENTER_CRITICAL(&mux);
  for (uint8_t id = curParent; id && depth < 6;) {
    int found = -1;
    for (int i = 0; i < nNodes; i++) if (nodes[i].id == id) { found = i; break; }
    if (found < 0) break;
    chain[depth++] = nodes[found].label;
    id = nodes[found].parent;
  }
  char crumb[96] = "Menu";
  for (int d = depth - 1; d >= 0; d--) { strlcat(crumb, " > ", sizeof(crumb)); strlcat(crumb, chain[d], sizeof(crumb)); }
  m.count = lvlN;
  m.sel = sel;
  for (int j = 0; j < lvlN; j++) {
    strlcpy(m.label[j], nodes[lvl[j]].label, sizeof(m.label[j]));
    m.sub[j] = nodes[lvl[j]].kind == 'm';
  }
  const char *kind = lvlN ? &nodes[lvl[sel]].kind : nullptr;
  portEXIT_CRITICAL(&mux);
  int cl = strlen(crumb);
  strlcpy(m.crumb, cl > 22 ? crumb + cl - 22 : crumb, sizeof(m.crumb));
  const char *what = !kind ? "" : *kind == 'm' ? "Enter: open" : *kind == 'r' ? "Enter: run" : *kind == 'k' ? "Enter: key" : "Enter: send";
  snprintf(m.hint, sizeof(m.hint), "%s | hold < back", what);
  if (kind && *kind == 'u')
    strlcpy(m.hint, refreshAt ? "Searching skills..." : refreshNote[0] ? refreshNote : "Enter: search skills", sizeof(m.hint));
}

// ───────────────────────── elegir servidor / escribir IP ─────────────────────────
static uint8_t srvSel = 0, ipOct[4] = {192, 168, 0, 1}, ipPos = 3;

static void serverOpen() {
  screen = SC_SERVER;
  srvSel = 0;
  scanNow = true;
}

static void ipOpen() {                                 // arranca con tu red actual y el ultimo numero guardado
  char cur[64];
  getServer(cur, sizeof(cur));
  IPAddress saved, mine = WiFi.localIP();
  bool ok = saved.fromString(cur);
  for (int i = 0; i < 3; i++) ipOct[i] = wifiUp ? mine[i] : ok ? saved[i] : ipOct[i];
  if (ok) ipOct[3] = saved[3];
  ipPos = 3;                                           // casi siempre solo cambia el ultimo
  screen = SC_IP;
}

static void serverKey(int i) {                         // lista: [encontrados..., Type IP, Search, WiFi, Back]
  int count = nFound + 4;
  if (i == 0) { srvSel = (srvSel + count - 1) % count; return; }
  if (i == 2) { srvSel = (srvSel + 1) % count; return; }
  int n = nFound;
  if (srvSel < n) { setServer(found[srvSel].ip); screen = SC_MAIN; }
  else if (srvSel == n) ipOpen();
  else if (srvSel == n + 1) { scanNow = true; srvSel = 0; }
  else if (srvSel == n + 2) { wifiSetupReq = true; screen = SC_MAIN; }
  else screen = SC_MAIN;
}

static void ipKey(int i) {
  if (i == 0) ipOct[ipPos]--;                          // uint8_t: 0 -> 255
  else if (i == 2) ipOct[ipPos]++;
  else if (ipPos < 3) ipPos++;
  else {
    char s[16];
    snprintf(s, sizeof(s), "%u.%u.%u.%u", ipOct[0], ipOct[1], ipOct[2], ipOct[3]);
    setServer(s);
    screen = SC_MAIN;
  }
}

static void fillServerView(MenuView &m) {
  m = MenuView();
  portENTER_CRITICAL(&mux);
  int n = nFound;
  for (int i = 0; i < n; i++) strlcpy(m.label[i], found[i].name, sizeof(m.label[i]));
  m.count = n + 4;
  if (srvSel >= m.count) srvSel = 0;
  m.sel = srvSel;
  char ip[16] = "";
  if (srvSel < n) strlcpy(ip, found[srvSel].ip, sizeof(ip));
  portEXIT_CRITICAL(&mux);
  strlcpy(m.label[n], "Type IP", sizeof(m.label[0]));
  strlcpy(m.label[n + 1], "Search", sizeof(m.label[0]));
  strlcpy(m.label[n + 2], "WiFi", sizeof(m.label[0]));
  strlcpy(m.label[n + 3], "Back", sizeof(m.label[0]));
  if (scanning || scanNow) strlcpy(m.crumb, "Server: searching...", sizeof(m.crumb));
  else snprintf(m.crumb, sizeof(m.crumb), "Server: %d found", n);
  if (ip[0]) snprintf(m.hint, sizeof(m.hint), "%s", ip);
  else strlcpy(m.hint, srvSel == n ? "Enter the address" : srvSel == n + 1 ? "Scan the network" : srvSel == n + 2 ? "Change network" : "Close", sizeof(m.hint));
}

static void onShort(int i) {
  if (curMode == UI_PORTAL) {                          // configurando WiFi: solo "reintentar"
    if (i == 1) portal_retry();
    return;
  }
  if (screen == SC_SERVER) { serverKey(i); return; }
  if (screen == SC_IP) { ipKey(i); return; }
  if (screen == SC_MAIN && (curMode == UI_OFFLINE || curMode == UI_PAIR)) {    // sin conexion no se mandan teclas
    if (i == 1) serverOpen();
    return;
  }
  if (screen == SC_MENU) { menuKey(i); return; }
  if (screen == SC_RESULT) {
    if (i == 0 && resScroll > 0) resScroll--;
    else if (i == 1) screen = SC_MENU;
    else if (i == 2 && resScroll < OUT_MAX_LINES) resScroll++;
    return;
  }
  if (curMode == UI_PERMISSION) {
    if (i == 0) sendKey("esc");
    else if (i == 1) sendKey("enter");
    else sendKey("2");
  } else if (curMode == UI_WORKING) {
    if (i == 0) sendKey("esc");
  } else {
    if (i == 0) sendKey("up");
    else if (i == 1) sendKey("enter");
    else sendKey("down");
  }
}

static void pollButtons() {
  uint32_t now = millis();
  for (int i = 0; i < 3; i++) {
    Btn &b = btns[i];
    bool lvl = digitalRead(b.pin) == LOW;
    if (lvl != b.down && now - b.changedAt > 25) {         // antirrebote
      b.changedAt = now;
      b.down = lvl;
      if (lvl) {
        b.downAt = now;
        b.longDone = false;
        b.repeatAt = now + 400;
        lastActivity = now;
        pressedMask |= (1 << i);
        pressedUntil = now + 160;
      } else if (!b.longDone) {
        onShort(i);
      }
    }
    if (screen == SC_IP && i != 1) {                         // mantener [<]/[>] repite, cada vez mas rapido
      if (b.down && (int32_t)(now - b.repeatAt) >= 0 && btns[0].down + btns[1].down + btns[2].down == 1) {
        b.longDone = true;
        b.repeatAt = now + (now - b.downAt > 1800 ? 40 : 130);
        lastActivity = now;
        ipKey(i);
      }
    } else if (b.down && !b.longDone && now - b.downAt >= LONG_PRESS_MS) {
      if (i == 0) {                                          // [<] largo: atras en el menu, o Esc
        b.longDone = true;
        if (screen == SC_MENU) menuBack();
        else if (screen == SC_SERVER) screen = SC_MAIN;
        else if (screen == SC_RESULT) screen = SC_MENU;
        else if (curMode != UI_OFFLINE && curMode != UI_PAIR && curMode != UI_PORTAL) sendKey("esc");
      } else if (i == 1 && screen == SC_IP) {                // [ENTER] largo: numero anterior, o salir
        b.longDone = true;
        if (ipPos > 0) ipPos--;
        else screen = SC_SERVER;
      } else if (i == 1 && screen == SC_MAIN && curMode != UI_PERMISSION && curMode != UI_OFFLINE && curMode != UI_PAIR && curMode != UI_PORTAL) {   // [ENTER] largo: abrir el menu
        b.longDone = true;
        menuOpen();
      }
    }
  }
  // varios botones a la vez = combinacion: no dispara las acciones de cada uno
  static uint32_t allDownSince = 0;
  int downs = btns[0].down + btns[1].down + btns[2].down;
  if (downs >= 2) for (auto &b : btns) if (b.down) b.longDone = true;
  if (downs == 3) {
    if (!allDownSince) allDownSince = now;
    if (now - allDownSince >= POWER_HOLD_MS) powerOff();     // 3 botones mantenidos = apagar
  } else allDownSince = 0;
  static uint32_t bootSince = 0;
  if (btns[0].down && btns[2].down && !btns[1].down) {       // [<] + [>] mantenidos = modo boot
    if (!bootSince) bootSince = now;
    if (now - bootSince >= BOOT_HOLD_MS) enterBootloader();
  } else bootSince = 0;
  if (pressedMask && (int32_t)(now - pressedUntil) > 0) pressedMask = 0;
}

// ───────── setup / loop ─────────
static int batteryPct() {
  float v = BAT_Get_Volts();
  return constrain((int)((v - 3.3f) / (4.2f - 3.3f) * 100.0f), 0, 100);
}

void setup() {
  Serial.begin(115200);
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1) {
    for (auto &b : btns) { rtc_gpio_deinit((gpio_num_t)b.pin); pinMode(b.pin, INPUT_PULLUP); }
    delay(20);
    // encender solo con [ENTER] + [>] mantenidos (evita encendidos por roces en el bolsillo)
    auto combo = [] { return !digitalRead(PIN_BTN_ENTER) && !digitalRead(PIN_BTN_RIGHT); };
    uint32_t t0 = millis();
    while (!combo() && anyButtonDown() && millis() - t0 < 800) delay(10);   // margen para apretar el segundo
    t0 = millis();
    while (combo() && millis() - t0 < WAKE_HOLD_MS) delay(10);
    if (millis() - t0 < WAKE_HOLD_MS) enterSleep();
  }
  for (auto &b : btns) {
    pinMode(b.pin, INPUT_PULLUP);
    delayMicroseconds(50);
    b.down = b.longDone = !digitalRead(b.pin);   // lo que siga apretado al encender no cuenta como pulsacion
  }
  neopixelWrite(38, 0, 0, 0);   // LED RGB de la placa (GPIO38) apagado
  BAT_Init();
  LCD_Init();
  Set_Backlight(BACKLIGHT_ON);
  ui_init();
  prefs.begin("cremote", false);
  String saved = prefs.getString("host", SERVER_HOST);
  strlcpy(serverHost, saved.c_str(), sizeof(serverHost));
  xTaskCreatePinnedToCore(netTask, "net", 16384, nullptr, 2, nullptr, 0);
  lastActivity = millis();
}

void loop() {
  static uint32_t lastDraw = 0, lastBat = 0;
  static int pct = 100;
  static UiMode lastMode = UI_OFFLINE;
  uint32_t now = millis();

  pollButtons();

  if (now - lastBat > 2000) { pct = batteryPct(); lastBat = now; }

  if (now - lastDraw >= 100) {
    lastDraw = now;
    UiData d;
    portENTER_CRITICAL(&mux);
    d = net;
    portEXIT_CRITICAL(&mux);

    bool serverOk = lastOkMs && (now - lastOkMs < 3000);
    if (!wifiUp || !serverOk) d.mode = UI_OFFLINE;
    if (wifiUp && !serverOk && unpairedMs && now - unpairedMs < 4000) {
      d.mode = UI_PAIR;
      snprintf(d.pairKey, sizeof(d.pairKey), "%.4s-%.4s-%.4s-%.4s", pairKey, pairKey + 4, pairKey + 8, pairKey + 12);
    }
    if (portal_active()) {
      d.mode = UI_PORTAL;
      screen = SC_MAIN;
      strlcpy(d.apSsid, portal_ssid(), sizeof(d.apSsid));
      strlcpy(d.apPass, portal_pass(), sizeof(d.apPass));
      strlcpy(d.msg, portal_status(), sizeof(d.msg));
    }
    d.wifi = wifiUp;
    d.server = serverOk;
    d.batPct = pct;
    d.pressed = pressedMask;
    curMode = d.mode;                                       // estado real de Claude Code
    getServer(d.host, sizeof(d.host));
    if (screen == SC_SERVER && serverOk) screen = SC_MAIN;  // volvio la conexion
    choosing = screen == SC_SERVER || screen == SC_IP;

    if (seenGen != menuGen) { seenGen = menuGen; reopenPath(); }
    if (refreshAt && menuFetches != refreshMark) {
      refreshAt = 0;
      snprintf(refreshNote, sizeof(refreshNote), "%d skills loaded", countSkills());
    } else if (refreshAt && now - refreshAt > 6000) {
      refreshAt = 0;
      strlcpy(refreshNote, "No answer from server", sizeof(refreshNote));
    }
    if (screen != SC_MAIN && curMode == UI_PERMISSION) screen = SC_MAIN;   // un aviso de permiso tiene prioridad
    if (screen == SC_MENU) {
      static MenuView mv;
      fillMenuView(mv);
      ui_set_menu(mv);
      d.mode = UI_MENU;
    } else if (screen == SC_SERVER) {
      static MenuView sv;
      fillServerView(sv);
      ui_set_menu(sv);
      d.mode = UI_MENU;
    } else if (screen == SC_IP) {
      d.mode = UI_IPEDIT;
      memcpy(d.ip, ipOct, 4);
      d.ipPos = ipPos;
    } else if (screen == SC_RESULT) {
      d.mode = UI_RESULT;
      d.scroll = resScroll;
      strlcpy(d.xtitle, resTitle, sizeof(d.xtitle));
      if (runFailed) { d.xstat = 'e'; d.nout = 1; strlcpy(d.out[0], "No response from server", sizeof(d.out[0])); }
      else if (!runAck) { d.xstat = 'r'; d.nout = 0; }
    }

    if (d.mode != lastMode) { lastActivity = now; lastMode = d.mode; }
    bool keepBright = (d.mode == UI_PERMISSION || d.mode == UI_WORKING || d.mode == UI_RESULT || d.mode == UI_PORTAL);
    static uint8_t lastBl = 255;
    uint8_t bl = (keepBright || now - lastActivity < DIM_AFTER_MS) ? BACKLIGHT_ON : BACKLIGHT_DIM;
    if (bl != lastBl) { Set_Backlight(bl); lastBl = bl; }

    ui_draw(d);
  }
  delay(4);
}
