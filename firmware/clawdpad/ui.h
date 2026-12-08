#pragma once
#include <Arduino.h>

enum UiMode : uint8_t { UI_OFFLINE, UI_IDLE, UI_WORKING, UI_PERMISSION, UI_DONE, UI_MENU, UI_RESULT, UI_IPEDIT, UI_PORTAL, UI_PAIR };

#define OUT_MAX_LINES 32
#define OUT_COLS      28
#define MENU_MAX_ITEMS 24

struct UiData {
  UiMode   mode = UI_OFFLINE;
  bool     ble = false, wifi = false, server = false;
  int      batPct = 100;
  uint32_t elapsed = 0;         // segundos (turno en curso, o duracion del ultimo turno)
  uint32_t age = 0;             // segundos desde el ultimo cambio de estado
  char     tool[24]   = "";
  char     detail[160] = "";
  char     msg[96]    = "";
  char     prompt[96] = "";
  char     hist[2][56] = {"", ""};
  // resultado de una accion ejecutada en la compu (pantalla UI_RESULT)
  char     xstat = 'n';         // n = nada, r = ejecutando, o = ok, e = error
  char     xtitle[24] = "";
  char     out[OUT_MAX_LINES][OUT_COLS + 2] = {};
  uint8_t  nout = 0;
  uint8_t  scroll = 0;
  char     host[24]   = "";       // servidor guardado (pantalla sin conexion)
  uint8_t  ip[4] = {0, 0, 0, 0}, ipPos = 3;   // editor de IP
  char     apSsid[24] = "", apPass[12] = "";  // AP de configuracion WiFi
  char     pairKey[20] = "";    // clave para emparejar con el servidor
  uint8_t  pressed = 0;         // bit0 = [<], bit1 = [ENTER], bit2 = [>] (feedback visual)
};

// Menu horizontal (pantalla UI_MENU): el nivel actual con el item elegido
struct MenuView {
  char    crumb[40] = "";
  uint8_t count = 0, sel = 0;
  char    label[MENU_MAX_ITEMS][24] = {};
  bool    sub[MENU_MAX_ITEMS] = {};
  char    hint[32] = "";            // que hace Enter con el item elegido
};

void ui_init();
void ui_set_menu(const MenuView &m);
void ui_goodbye();                 // pantalla de apagado
void ui_bootmode();                // pantalla antes de entrar en modo boot
void ui_draw(const UiData &d);     // dibuja y envia el cuadro a la pantalla
bool ui_animated(const UiData &d); // true si el modo actual tiene animacion continua
