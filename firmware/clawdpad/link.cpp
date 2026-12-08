#include "link.h"
#include <HTTPClient.h>
#include <mbedtls/md.h>

static char key[17] = "";
static char session[20] = "0";   // la da el servidor; cambia cuando se reinicia
static char boot[9] = "";        // distinto en cada arranque de la placa
static uint32_t seq = 0;         // sube en cada pedido: el servidor rechaza repetidos

void link_init(const char *k) {
  strlcpy(key, k, sizeof(key));
  snprintf(boot, sizeof(boot), "%08lx", (unsigned long)esp_random());
}

void link_new_key(char *out) {
  static const char abc[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   // 32 simbolos, sin 0/O ni 1/I
  for (int i = 0; i < 16; i++) out[i] = abc[esp_random() & 31];
  out[16] = 0;
}

static String sign(const String &msg) {
  uint8_t mac[32];
  mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t *)key, strlen(key),
                  (const uint8_t *)msg.c_str(), msg.length(), mac);
  char hex[65];
  for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", mac[i]);
  return String(hex);
}

static bool sameSig(const String &a, const String &b) {   // comparacion en tiempo constante
  if (a.length() != b.length()) return false;
  uint8_t diff = 0;
  for (unsigned i = 0; i < a.length(); i++) diff |= a[i] ^ b[i];
  return diff == 0;
}

LinkResult link_request(const char *host, uint16_t port, const char *method, const char *path,
                        const char *body, String *reply, uint16_t timeoutMs) {
  for (int attempt = 0; attempt < 2; attempt++) {
    HTTPClient http;
    http.setConnectTimeout(700);
    http.setTimeout(timeoutMs);
    if (!host[0] || !http.begin(host, port, path)) return LINK_FAIL;
    String id = String(session) + "\n" + boot + "\n" + String(++seq) + "\n";
    String mac = sign(String("req\n") + id + method + "\n" + path + "\n" + body);
    http.addHeader("X-Clawd", String(session) + ":" + boot + ":" + String(seq) + ":" + mac);
    const char *wanted[] = {"X-Clawd-Sig"};
    http.collectHeaders(wanted, 1);
    int code = http.sendRequest(method, (uint8_t *)body, strlen(body));
    if (code != 200 && code != 401) { http.end(); return LINK_FAIL; }
    String text = http.getString();
    String got = http.header("X-Clawd-Sig");
    http.end();

    if (code == 200) {
      // una respuesta sin firma valida no se usa: podria ser un servidor falso
      if (!sameSig(got, sign(String("res\n") + id + text))) return LINK_UNPAIRED;
      if (reply) *reply = text;
      return LINK_OK;
    }
    // 401: puede ser que el servidor se haya reiniciado (sesion nueva) -> reintentar una vez
    if (!text.startsWith("S ")) return LINK_FAIL;
    String s = text.substring(2);
    s.trim();
    if (s == session) return LINK_UNPAIRED;
    strlcpy(session, s.c_str(), sizeof(session));
  }
  return LINK_UNPAIRED;
}
