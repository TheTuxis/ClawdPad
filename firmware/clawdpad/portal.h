#pragma once
#include <Arduino.h>

// Configuracion de WiFi desde el telefono: si no hay red, la placa crea su propio AP con una web.
// Todas las funciones (salvo las de lectura para la pantalla) se llaman desde la tarea de red.

void wifi_begin();                 // carga la red guardada y empieza a conectar
void portal_start(bool manual);    // levanta el AP y la web
void portal_loop();                // atender mientras el portal esta activo
void portal_retry();               // (desde los botones) volver a probar la red guardada

bool portal_active();
const char *portal_ssid();
const char *portal_pass();
const char *portal_status();       // texto corto para la pantalla

// la implementa el .ino
void getServer(char *out, size_t n);
void setServer(const char *host);
