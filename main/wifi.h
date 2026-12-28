#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

// Connects as a station and keeps reconnecting forever (phone hotspots come and go).
esp_err_t wifi_start(const char *ssid, const char *password);

bool wifi_is_connected(void);
bool wifi_wait_connected(TickType_t timeout);
int  wifi_get_rssi(void);   // dBm, 0 if not connected
