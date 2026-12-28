#pragma once

#include <stdint.h>

#define APP_CONFIG_FILE "/sdcard/rtk.cfg"

typedef struct {
    char     wifi_ssid[33];
    char     wifi_pass[65];
    char     ntrip_host[64];
    uint16_t ntrip_port;
    char     ntrip_mount[64];
    char     ntrip_user[64];
    char     ntrip_pass[64];
    uint8_t  ntrip_version;     // 1 or 2
    uint16_t gga_interval_s;    // 0 = never send GGA
} app_config_t;

extern app_config_t g_config;

// Loads defaults from menuconfig, then overrides them from APP_CONFIG_FILE
// (key=value lines) if the SD card is mounted.
void app_config_load(void);
