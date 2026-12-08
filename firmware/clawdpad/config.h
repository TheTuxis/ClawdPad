#pragma once

// ───────── WiFi y servidor ─────────
// No hace falta editar nada: la placa crea un AP para configurar el WiFi y busca el servidor sola.
#if __has_include("secrets.h")
#include "secrets.h"
#else
#define WIFI_SSID    ""
#define WIFI_PASS    ""
#define SERVER_HOST  ""
#endif
#define SERVER_PORT  8765

// ───────── Botones (cada switch: un pin al GPIO, el otro a GND) ─────────
#define PIN_BTN_LEFT   4    // [<]
#define PIN_BTN_ENTER  5    // [ENTER]
#define PIN_BTN_RIGHT  6    // [>]

#define WIFI_PORTAL_AFTER_MS 20000   // sin WiFi este tiempo: levantar el AP de configuracion
#define BOOT_HOLD_MS   10000 // [<] + [>] mantenidos: modo boot para flashear
#define LONG_PRESS_MS  600  // pulsacion larga en [<] = Esc
#define POWER_HOLD_MS  1500 // los 3 botones a la vez este tiempo = apagar
#define WAKE_HOLD_MS   5000  // [ENTER] + [>] mantenidos: encender

// ───────── Pantalla ─────────
#define BACKLIGHT_ON    90  // 0-100
#define BACKLIGHT_DIM   12  // brillo tras inactividad
#define DIM_AFTER_MS    30000
