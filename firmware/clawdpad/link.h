#pragma once
#include <Arduino.h>

// Pedidos firmados al servidor (HMAC-SHA256 con la clave del control, en los dos sentidos).
// La clave la genera la placa; se copia una vez en la compu con  clawdpad_server.py --pair <clave>

enum LinkResult : uint8_t { LINK_OK, LINK_UNPAIRED, LINK_FAIL };

void link_init(const char *key);   // 16 caracteres
void link_new_key(char *out);      // genera una clave nueva (17 bytes)
LinkResult link_request(const char *host, uint16_t port, const char *method, const char *path,
                        const char *body = "", String *reply = nullptr, uint16_t timeoutMs = 900);
