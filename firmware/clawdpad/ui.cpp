// Interfaz apaisada 320x172 con estilo de terminal de Claude Code.
// Dibuja en un framebuffer RGB565 (Adafruit_GFX) y lo envia con el driver ST7789 de Waveshare.
#include "ui.h"
#include "config.h"
#include "Display_ST7789.h"
#include <Adafruit_GFX.h>
#include <Fonts/FreeMono9pt7b.h>
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeMonoBold12pt7b.h>
#include <math.h>

// ── colores (tema oscuro de Claude Code) ──
#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
static const uint16_t C_BG     = RGB(16, 16, 16);
static const uint16_t C_FG     = RGB(232, 232, 232);
static const uint16_t C_DIM    = RGB(140, 140, 140);
static const uint16_t C_BORDER = RGB(72, 72, 72);
static const uint16_t C_ORANGE = RGB(217, 119, 87);    // naranja de Claude
static const uint16_t C_GREEN  = RGB(78, 186, 101);
static const uint16_t C_RED    = RGB(255, 107, 128);
static const uint16_t C_LAV    = RGB(177, 185, 249);   // color de los avisos de permiso
static const uint16_t C_AMBER  = RGB(255, 193, 7);
static const uint16_t C_BLACK  = RGB(0, 0, 0);

static const int W = 320, H = 172;
static const int CW9 = 11, CW12 = 14;                  // ancho de caracter (FreeMono 9pt / 12pt)

static GFXcanvas16 *cv = nullptr;
static MenuView mv;

extern void LCD_WriteData_nbyte(uint8_t *SetData, uint8_t *ReadData, uint32_t Size);

// ───────────────────────── utilidades ─────────────────────────
static void txt(int x, int y, const char *s, uint16_t col, const GFXfont *f = &FreeMono9pt7b) {
  cv->setFont(f);
  cv->setTextColor(col);
  cv->setCursor(x, y);
  cv->print(s);
}

// Copia src a dst recortando a "cols" caracteres (con "..." si no entra)
static void fit(char *dst, size_t n, const char *src, int cols) {
  int len = strlen(src);
  if (cols > (int)n - 1) cols = n - 1;
  if (len <= cols) { strlcpy(dst, src, n); return; }
  if (cols < 4) { strlcpy(dst, src, cols + 1); return; }
  memcpy(dst, src, cols - 3);
  strcpy(dst + cols - 3, "...");
}

// Parte "s" en lineas de "cols" caracteres (corta en espacios cuando puede)
static int wrap(const char *s, int cols, char lines[][40], int maxLines) {
  int n = 0, len = strlen(s), i = 0;
  while (i < len && n < maxLines) {
    while (i < len && s[i] == ' ') i++;
    int end = i + cols;
    if (end >= len) end = len;
    else {
      int sp = end;
      while (sp > i && s[sp] != ' ') sp--;
      if (sp > i) end = sp;
    }
    int l = end - i;
    if (l > 39) l = 39;
    memcpy(lines[n], s + i, l);
    lines[n][l] = 0;
    n++;
    i = end;
  }
  if (i < len && n > 0) {                                // quedo texto sin mostrar: marcar con "..."
    int l = strlen(lines[n - 1]);
    if (l > 3) strcpy(lines[n - 1] + (l > cols ? cols : l) - 3, "...");
  }
  return n;
}

// ───────────────────────── glifos dibujados ─────────────────────────
static void star(int cx, int cy, int r, uint16_t c, float rot) {     // asterisco de Claude
  for (int i = 0; i < 4; i++) {
    float a = rot + i * (M_PI / 4.0f);
    int dx = lroundf(cosf(a) * r), dy = lroundf(sinf(a) * r);
    cv->drawLine(cx - dx, cy - dy, cx + dx, cy + dy, c);
    cv->drawLine(cx - dx + 1, cy - dy, cx + dx + 1, cy + dy, c);
  }
  cv->fillCircle(cx, cy, 2, c);
}
static void bullet(int x, int baseline, uint16_t c) { cv->fillCircle(x + 4, baseline - 5, 4, c); }
static void elbow(int x, int baseline, uint16_t c) {                  // "⎿"
  cv->drawFastVLine(x + 3, baseline - 14, 10, c);
  cv->drawFastHLine(x + 3, baseline - 5, 7, c);
}
static void chevron(int x, int baseline, uint16_t c) {                // "❯"
  cv->drawLine(x, baseline - 13, x + 6, baseline - 7, c);
  cv->drawLine(x + 6, baseline - 7, x, baseline - 1, c);
  cv->drawLine(x + 1, baseline - 13, x + 7, baseline - 7, c);
  cv->drawLine(x + 7, baseline - 7, x + 1, baseline - 1, c);
}
static void iconEnter(int cx, int cy, uint16_t c) {                   // "⏎"
  cv->drawLine(cx + 6, cy - 6, cx + 6, cy + 2, c);
  cv->drawLine(cx + 6, cy + 2, cx - 5, cy + 2, c);
  cv->drawLine(cx - 5, cy + 2, cx - 1, cy - 2, c);
  cv->drawLine(cx - 5, cy + 2, cx - 1, cy + 6, c);
}
static void iconLeft(int cx, int cy, uint16_t c)  { cv->fillTriangle(cx - 5, cy, cx + 4, cy - 6, cx + 4, cy + 6, c); }
static void iconRight(int cx, int cy, uint16_t c) { cv->fillTriangle(cx + 5, cy, cx - 4, cy - 6, cx - 4, cy + 6, c); }

// ───────────────────────── mascota (Clawd) ─────────────────────────
// Proporciones del Clawd original (grilla de "u" pixeles):
//   cuerpo 12x8, brazos 2x2 a media altura (fuera del cuerpo), 4 patas 1x2 en x=1,3,8,10, ojos 1x2 en x=2 y x=9.
// Tamano total: 16u x 10u.
enum Eyes { E_NORMAL, E_HAPPY, E_THINK, E_SURPRISE, E_SLEEP };

static void mascot(int x, int y, Eyes e, uint32_t t, int u = 4) {
  const uint16_t o = C_ORANGE, k = C_BLACK;
  int bx = x + 2 * u;                                                   // origen del cuerpo
  cv->fillRect(bx, y, 12 * u, 8 * u, o);                                // cuerpo
  cv->fillRect(x, y + 4 * u, 2 * u, 2 * u, o);                          // brazo izquierdo
  cv->fillRect(bx + 12 * u, y + 4 * u, 2 * u, 2 * u, o);                // brazo derecho
  static const uint8_t legs[4] = {1, 3, 8, 10};
  for (int i = 0; i < 4; i++) cv->fillRect(bx + legs[i] * u, y + 8 * u, u, 2 * u, o);   // patas
  int lx = bx + 2 * u, rx = bx + 9 * u, ey = y + 2 * u;                 // ojos (x de la esquina izq.)
  switch (e) {
    case E_NORMAL: {
      bool blink = (t % 3800) < 130;
      int h = blink ? u / 2 : 2 * u, yy = blink ? ey + u : ey;
      cv->fillRect(lx, yy, u, h, k);
      cv->fillRect(rx, yy, u, h, k);
    } break;
    case E_HAPPY:                                                        // "^ ^" en bloques
      for (int i = 0; i < 2; i++) {
        int ex = i ? rx : lx;
        cv->fillRect(ex - u, ey + u, u, u, k);
        cv->fillRect(ex,     ey,     u, u, k);
        cv->fillRect(ex + u, ey + u, u, u, k);
      }
      break;
    case E_THINK: {                                                      // ojos chicos mirando arriba
      int dx = ((t / 700) % 2) ? u / 2 : 0;
      cv->fillRect(lx + dx, ey - u / 2, u, u + u / 2, k);
      cv->fillRect(rx + dx, ey - u / 2, u, u + u / 2, k);
    } break;
    case E_SURPRISE:                                                     // ojos grandes huecos
      for (int i = 0; i < 2; i++) {
        int ex = (i ? rx : lx) - u / 2;
        cv->fillRect(ex, ey, 2 * u, 2 * u, k);
        cv->fillRect(ex + u / 2, ey + u / 2, u, u, o);
      }
      break;
    case E_SLEEP:
      cv->fillRect(lx - u / 2, ey + u, 2 * u, u / 2, k);
      cv->fillRect(rx - u / 2, ey + u, 2 * u, u / 2, k);
      txt(x + 14 * u, y - 2, (t / 900) % 2 ? "z" : "Z", C_DIM);
      break;
  }
}

// ───────────────────────── cabecera y pie ─────────────────────────
static void header(const UiData &d, uint32_t t) {
  star(14, 13, 8, C_ORANGE, d.mode == UI_WORKING ? t / 350.0f : 0.4f);
  txt(30, 18, "Claude Code", C_FG, &FreeMonoBold9pt7b);

  // bateria
  char pct[6];
  snprintf(pct, sizeof(pct), "%d%%", d.batPct);
  int pw = strlen(pct) * CW9;
  int px = W - 6 - pw;
  uint16_t bc = d.batPct > 30 ? C_GREEN : (d.batPct > 15 ? C_AMBER : C_RED);
  txt(px, 18, pct, bc);
  int ix = px - 26;
  cv->drawRect(ix, 7, 20, 11, bc);
  cv->fillRect(ix + 20, 10, 2, 5, bc);
  int fw = constrain(d.batPct, 0, 100) * 16 / 100;
  cv->fillRect(ix + 2, 9, fw, 7, bc);
  // BLE / WiFi

  uint16_t wc = (d.wifi && d.server) ? C_GREEN : (d.wifi ? C_AMBER : C_DIM);
  txt(ix - 8 - 2 * CW9, 18, "WF", wc);
  cv->drawFastHLine(0, 27, W, C_BORDER);
}

enum Icon { IC_NONE, IC_LEFT, IC_ENTER, IC_RIGHT };

static void chip(int idx, const char *label, Icon icon, uint16_t col, bool enabled, bool pressed) {
  const int w = 100, h = 25, y = 144, x = 5 + idx * (w + 5);
  uint16_t line = enabled ? col : C_BORDER;
  uint16_t fg = pressed ? C_BLACK : (enabled ? col : C_BORDER);
  if (pressed) cv->fillRoundRect(x, y, w, h, 5, col);
  else cv->drawRoundRect(x, y, w, h, 5, line);
  int tw = strlen(label) * CW9, iw = (icon != IC_NONE) ? 20 : 0;
  int sx = x + (w - tw - iw) / 2;
  int cy = y + h / 2;
  if (icon == IC_LEFT)       { iconLeft(sx + 6, cy, fg);  sx += iw; }
  else if (icon == IC_ENTER) { iconEnter(sx + 7, cy, fg); sx += iw; }
  txt(sx, y + 17, label, fg);
  if (icon == IC_RIGHT) iconRight(sx + tw + 12, cy, fg);
}

static void footer(const UiData &d) {
  bool pL = d.pressed & 1, pE = d.pressed & 2, pR = d.pressed & 4;
  switch (d.mode) {
    case UI_WORKING:
      chip(0, "Esc", IC_LEFT, C_ORANGE, true, pL);
      chip(1, "-", IC_NONE, C_DIM, false, false);
      chip(2, "-", IC_NONE, C_DIM, false, false);
      break;
    case UI_PERMISSION:
      chip(0, "No", IC_LEFT, C_RED, true, pL);
      chip(1, "Yes", IC_ENTER, C_GREEN, true, pE);
      chip(2, "Always", IC_RIGHT, C_LAV, true, pR);
      break;
    case UI_MENU:
      chip(0, "Prev", IC_LEFT, C_FG, true, pL);
      chip(1, "Select", IC_ENTER, C_ORANGE, true, pE);
      chip(2, "Next", IC_RIGHT, C_FG, true, pR);
      break;
    case UI_RESULT:
      chip(0, "Up", IC_LEFT, C_FG, true, pL);
      chip(1, "Close", IC_ENTER, C_ORANGE, true, pE);
      chip(2, "Down", IC_RIGHT, C_FG, true, pR);
      break;
    case UI_PAIR:
    case UI_OFFLINE:
      chip(0, "-", IC_NONE, C_DIM, false, false);
      chip(1, "Server", IC_ENTER, C_ORANGE, true, pE);
      chip(2, "-", IC_NONE, C_DIM, false, false);
      break;
    case UI_PORTAL:
      chip(0, "-", IC_NONE, C_DIM, false, false);
      chip(1, "Retry", IC_ENTER, C_ORANGE, true, pE);
      chip(2, "-", IC_NONE, C_DIM, false, false);
      break;
    case UI_IPEDIT:
      chip(0, "-1", IC_LEFT, C_FG, true, pL);
      chip(1, d.ipPos < 3 ? "Next" : "Save", IC_ENTER, C_ORANGE, true, pE);
      chip(2, "+1", IC_RIGHT, C_FG, true, pR);
      break;
    default:
      chip(0, "Prev", IC_LEFT, C_FG, true, pL);
      chip(1, "Enter", IC_ENTER, C_ORANGE, true, pE);
      chip(2, "Next", IC_RIGHT, C_FG, true, pR);
      break;
  }
}

// ───────────────────────── pantallas ─────────────────────────
static const char *VERBS[] = {"Thinking", "Pondering", "Cogitating", "Noodling", "Percolating",
                              "Ruminating", "Simmering", "Brewing"};

static void fmtDur(char *out, size_t n, uint32_t s) {
  if (s >= 3600) snprintf(out, n, "%luh %lum", (unsigned long)(s / 3600), (unsigned long)((s % 3600) / 60));
  else if (s >= 60) snprintf(out, n, "%lum %lus", (unsigned long)(s / 60), (unsigned long)(s % 60));
  else snprintf(out, n, "%lus", (unsigned long)s);
}

static void toolLine(int baseline, const char *s, uint16_t col, bool first) {
  char b[40];
  fit(b, sizeof(b), s, 26);
  if (first) bullet(8, baseline, C_FG);
  else elbow(8, baseline, C_DIM);
  txt(24, baseline, b, col);
}

static void screenWorking(const UiData &d, uint32_t t) {
  star(22, 50, 10, C_ORANGE, t / 300.0f);
  char verb[24];
  snprintf(verb, sizeof(verb), "%s...", VERBS[(t / 3500) % 8]);
  txt(42, 58, verb, C_ORANGE, &FreeMonoBold12pt7b);
  char dur[16], line[48];
  fmtDur(dur, sizeof(dur), d.elapsed);
  snprintf(line, sizeof(line), "(%s - esc to interrupt)", dur);
  txt(42, 82, line, C_DIM);
  mascot(262, 32, E_THINK, t, 3);
  if (d.hist[0][0]) toolLine(112, d.hist[0], C_FG, true);
  if (d.hist[1][0]) toolLine(132, d.hist[1], C_DIM, false);
}

static void promptBox(const UiData &d, uint32_t t) {
  cv->drawRoundRect(6, 96, 308, 38, 6, C_BORDER);
  txt(16, 121, ">", C_ORANGE, &FreeMonoBold9pt7b);
  char b[40];
  int n = 0;
  if (d.prompt[0]) { fit(b, sizeof(b), d.prompt, 24); n = strlen(b); txt(38, 121, b, C_DIM); }
  else txt(38, 121, "Hold ENTER = menu", C_DIM);
  if ((t / 500) % 2 == 0) cv->fillRect(38 + n * CW9, 107, CW9 - 2, 17, C_FG);   // cursor
}

static void screenIdle(const UiData &d, uint32_t t, bool done) {
  mascot(8, 40, done ? E_HAPPY : E_NORMAL, t);
  if (done) {
    bullet(86, 56, C_GREEN);
    txt(100, 58, "Done", C_GREEN, &FreeMonoBold12pt7b);
    char dur[16], line[32];
    fmtDur(dur, sizeof(dur), d.elapsed);
    snprintf(line, sizeof(line), "(%s)", dur);
    txt(100 + 4 * CW12 + 8, 58, line, C_DIM);
    txt(86, 82, "Waiting for input", C_DIM);
  } else {
    txt(86, 58, "Ready", C_ORANGE, &FreeMonoBold12pt7b);
    char b[40];
    fit(b, sizeof(b), d.msg[0] ? d.msg : "Waiting for input", 20);
    txt(86, 82, b, C_DIM);
  }
  promptBox(d, t);
}

static const char *permTitle(const char *tool) {
  if (!tool[0]) return "Permission";
  if (!strcmp(tool, "Bash")) return "Bash command";
  if (!strcmp(tool, "Edit") || !strcmp(tool, "MultiEdit")) return "Edit file";
  if (!strcmp(tool, "Write")) return "Create file";
  if (!strcmp(tool, "Read")) return "Read file";
  if (!strcmp(tool, "WebFetch")) return "Fetch URL";
  return tool;
}

static void screenPermission(const UiData &d, uint32_t t) {
  bool flash = (t / 450) % 2;
  uint16_t bc = flash ? C_LAV : RGB(120, 126, 180);
  cv->drawRoundRect(4, 32, 312, 106, 7, bc);
  cv->drawRoundRect(5, 33, 310, 104, 6, bc);
  char title[24];
  fit(title, sizeof(title), permTitle(d.tool), 12);
  txt(14, 56, title, C_LAV, &FreeMonoBold12pt7b);
  mascot(262, 38, E_SURPRISE, t, 3);
  char lines[3][40];
  int n = wrap(d.detail[0] ? d.detail : d.msg, 27, lines, 2);
  for (int i = 0; i < n; i++) txt(14, 82 + i * 19, lines[i], C_FG);
  txt(14, 128, "Do you want to proceed?", C_DIM);
}

static void screenOffline(const UiData &d, uint32_t t) {
  mascot(8, 40, E_SLEEP, t);
  txt(86, 58, "Offline", C_RED, &FreeMonoBold12pt7b);
  if (!d.wifi) txt(86, 82, "Connecting WiFi...", C_DIM);
  else txt(86, 82, "No server found", C_DIM);
  char b[40];
  fit(b, sizeof(b), d.host, 24);
  txt(14, 112, "Saved server:", C_DIM);
  txt(14, 132, b, C_FG, &FreeMonoBold9pt7b);
}


// ───────────────────────── menu horizontal ─────────────────────────
static void centered(int cx, int baseline, const char *s, uint16_t col, const GFXfont *f, int cw) {
  txt(cx - (int)strlen(s) * cw / 2, baseline, s, col, f);
}

static void screenMenu(const UiData &, uint32_t t) {
  char b[40];
  txt(8, 46, mv.crumb, C_DIM);
  mascot(276, 31, E_NORMAL, t, 2);
  if (mv.count == 0) {
    cv->drawRoundRect(60, 60, 200, 46, 8, C_BORDER);
    centered(160, 88, "No menu loaded", C_DIM, &FreeMono9pt7b, CW9);
    return;
  }
  // vecinos (con vuelta al principio)
  if (mv.count > 1) {
    int l = (mv.sel + mv.count - 1) % mv.count, r = (mv.sel + 1) % mv.count;
    cv->drawRoundRect(6, 64, 74, 34, 6, C_BORDER);
    fit(b, sizeof(b), mv.label[l], 6);
    centered(43, 86, b, C_DIM, &FreeMono9pt7b, CW9);
    cv->drawRoundRect(240, 64, 74, 34, 6, C_BORDER);
    fit(b, sizeof(b), mv.label[r], 6);
    centered(277, 86, b, C_DIM, &FreeMono9pt7b, CW9);
  }
  // item elegido
  bool sub = mv.sub[mv.sel];
  uint16_t bc = sub ? C_LAV : C_ORANGE;
  cv->fillRoundRect(86, 54, 148, 56, 8, RGB(36, 36, 36));
  cv->drawRoundRect(86, 54, 148, 56, 8, bc);
  cv->drawRoundRect(87, 55, 146, 54, 7, bc);
  char lines[2][40];
  int n = wrap(mv.label[mv.sel], 11, lines, 2);
  if (n <= 1) centered(160, 87, n ? lines[0] : "", C_FG, &FreeMonoBold9pt7b, CW9);
  else {
    centered(160, 80, lines[0], C_FG, &FreeMonoBold9pt7b, CW9);
    centered(160, 98, lines[1], C_FG, &FreeMonoBold9pt7b, CW9);
  }
  if (sub) iconRight(220, 82, bc);
  // puntos de posicion
  int step = mv.count > 16 ? 8 : 12, x0 = 160 - (mv.count - 1) * step / 2;
  for (int i = 0; i < mv.count; i++) {
    if (i == mv.sel) cv->fillCircle(x0 + i * step, 120, 3, bc);
    else cv->fillCircle(x0 + i * step, 120, 2, C_BORDER);
  }
  centered(160, 137, mv.hint, C_DIM, &FreeMono9pt7b, CW9);
}

static void screenResult(const UiData &d, uint32_t t) {
  char b[40];
  fit(b, sizeof(b), d.xtitle, 14);
  txt(8, 46, b, C_FG, &FreeMonoBold9pt7b);
  mascot(172, 31, d.xstat == 'r' ? E_THINK : d.xstat == 'o' ? E_HAPPY : E_SURPRISE, t, 2);
  if (d.xstat == 'r') {
    star(308, 40, 6, C_ORANGE, t / 250.0f);
    txt(216, 46, "running", C_ORANGE);
  } else if (d.xstat == 'o') txt(W - 8 - 2 * CW9, 46, "ok", C_GREEN);
  else txt(W - 8 - 5 * CW9, 46, "error", C_RED);
  cv->drawFastHLine(8, 54, W - 16, C_BORDER);
  const int rows = 5;
  int maxScroll = d.nout > rows ? d.nout - rows : 0;
  int sc = d.scroll > maxScroll ? maxScroll : d.scroll;
  if (d.xstat == 'r' && d.nout == 0) {
    txt(8, 80, "Waiting for result...", C_DIM);
    return;
  }
  for (int i = 0; i < rows && sc + i < d.nout; i++) txt(8, 72 + i * 17, d.out[sc + i], d.xstat == 'e' ? C_RED : C_FG);
  if (maxScroll > 0) {                                      // barra de desplazamiento
    int bh = 5 * 17 * rows / d.nout, by = 58 + (5 * 17 - bh) * sc / maxScroll;
    cv->fillRect(W - 4, by, 2, bh, C_BORDER);
  }
}

// ───────────────────────── editor de IP ─────────────────────────
static void screenIpEdit(const UiData &d, uint32_t t) {
  txt(8, 46, "Server address", C_DIM);
  mascot(276, 31, E_THINK, t, 2);
  for (int i = 0; i < 4; i++) {
    int x = 8 + i * 78;
    bool on = i == d.ipPos;
    if (on) cv->fillRoundRect(x, 64, 70, 44, 7, RGB(36, 36, 36));
    cv->drawRoundRect(x, 64, 70, 44, 7, on ? C_ORANGE : C_BORDER);
    if (on) cv->drawRoundRect(x + 1, 65, 68, 42, 6, C_ORANGE);
    char b[4];
    snprintf(b, sizeof(b), "%u", d.ip[i]);
    centered(x + 35, 93, b, on ? C_FG : C_DIM, &FreeMonoBold12pt7b, CW12);
    if (i < 3) cv->fillRect(x + 73, 98, 3, 3, C_DIM);
  }
  centered(160, 130, "Hold ENTER = back", C_DIM, &FreeMono9pt7b, CW9);
}

// ───────────────────────── configuracion de WiFi (AP propio) ─────────────────────────
static void screenPortal(const UiData &d, uint32_t t) {
  txt(8, 46, "WiFi setup", C_ORANGE, &FreeMonoBold9pt7b);
  mascot(276, 31, E_NORMAL, t, 2);
  txt(8, 66, "1. Join this network:", C_DIM);
  txt(30, 83, d.apSsid, C_FG, &FreeMonoBold9pt7b);
  txt(30, 100, "key:", C_DIM);
  txt(30 + 5 * CW9, 100, d.apPass, C_FG, &FreeMonoBold9pt7b);
  txt(8, 118, "2. Open 192.168.4.1", C_DIM);
  if (d.msg[0]) txt(8, 137, d.msg, C_AMBER);
}

// ───────────────────────── emparejar con el servidor ─────────────────────────
static void screenPair(const UiData &d, uint32_t t) {
  txt(8, 46, "Pair this remote", C_ORANGE, &FreeMonoBold9pt7b);
  mascot(276, 31, E_SURPRISE, t, 2);
  txt(8, 68, "On your Mac, run:", C_DIM);
  txt(8, 90, "clawdpad_server.py", C_FG);
  txt(8, 108, "  --pair", C_FG);
  cv->drawRoundRect(6, 114, 308, 26, 5, C_ORANGE);
  centered(160, 132, d.pairKey, C_FG, &FreeMonoBold9pt7b, CW9);
}

// ───────────────────────── envio a la pantalla ─────────────────────────
static void present() {
  uint16_t *buf = cv->getBuffer();
  // El driver de Waveshare configura la placa para recibir RGB565 little-endian (RAMCTRL 0xE8):
  // se envia el framebuffer tal cual, en franjas de 16 filas.
  for (int y = 0; y < H; y += 16) {
    int h = (H - y < 16) ? (H - y) : 16;
    LCD_SetCursor(0, y, W - 1, y + h - 1);
    LCD_WriteData_nbyte((uint8_t *)(buf + y * W), nullptr, W * h * 2);
  }
}

// ───────────────────────── API ─────────────────────────
void ui_set_menu(const MenuView &m) { mv = m; }

void ui_goodbye() {
  cv->fillScreen(C_BG);
  mascot(112, 40, E_SLEEP, 900, 6);
  txt(78, 140, "Powering off...", C_DIM, &FreeMonoBold9pt7b);
  present();
}

void ui_bootmode() {
  cv->fillScreen(C_BG);
  mascot(112, 24, E_SURPRISE, 0, 6);
  txt(111, 120, "Boot mode", C_ORANGE, &FreeMonoBold9pt7b);
  txt(61, 146, "Ready to flash (USB)", C_DIM);
  present();
}

void ui_init() {
  cv = new GFXcanvas16(W, H);
  cv->fillScreen(C_BG);
  mascot(112, 32, E_NORMAL, 0, 6);
  txt(104, 130, "Clawdpad", C_ORANGE, &FreeMonoBold12pt7b);
  present();
}

bool ui_animated(const UiData &) { return true; }

void ui_draw(const UiData &d) {
  uint32_t t = millis();
  cv->fillScreen(C_BG);
  header(d, t);
  switch (d.mode) {
    case UI_OFFLINE:    screenOffline(d, t); break;
    case UI_IDLE:       screenIdle(d, t, false); break;
    case UI_DONE:       screenIdle(d, t, true); break;
    case UI_WORKING:    screenWorking(d, t); break;
    case UI_PERMISSION: screenPermission(d, t); break;
    case UI_MENU:       screenMenu(d, t); break;
    case UI_RESULT:     screenResult(d, t); break;
    case UI_IPEDIT:     screenIpEdit(d, t); break;
    case UI_PORTAL:     screenPortal(d, t); break;
    case UI_PAIR:       screenPair(d, t); break;
  }
  footer(d);
  present();
}
