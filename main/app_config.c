#include "app_config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "storage.h"

static const char *TAG = "config";

app_config_t g_config;

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = '\0';
    return s;
}

static void apply(const char *key, const char *val)
{
    static const struct {
        const char *key;
        char *dst;
        size_t len;
    } strings[] = {
        {"wifi_ssid",   g_config.wifi_ssid,   sizeof(g_config.wifi_ssid)},
        {"wifi_pass",   g_config.wifi_pass,   sizeof(g_config.wifi_pass)},
        {"ntrip_host",  g_config.ntrip_host,  sizeof(g_config.ntrip_host)},
        {"ntrip_mount", g_config.ntrip_mount, sizeof(g_config.ntrip_mount)},
        {"ntrip_user",  g_config.ntrip_user,  sizeof(g_config.ntrip_user)},
        {"ntrip_pass",  g_config.ntrip_pass,  sizeof(g_config.ntrip_pass)},
    };

    for (size_t i = 0; i < sizeof(strings) / sizeof(strings[0]); i++) {
        if (!strcmp(key, strings[i].key)) {
            strlcpy(strings[i].dst, val, strings[i].len);
            return;
        }
    }
    if (!strcmp(key, "ntrip_port")) {
        g_config.ntrip_port = (uint16_t)atoi(val);
    } else if (!strcmp(key, "ntrip_version")) {
        g_config.ntrip_version = atoi(val) == 2 ? 2 : 1;
    } else if (!strcmp(key, "gga_interval")) {
        g_config.gga_interval_s = (uint16_t)atoi(val);
    } else {
        ESP_LOGW(TAG, "unknown key '%s'", key);
    }
}

static void load_file(void)
{
    FILE *f = fopen(APP_CONFIG_FILE, "r");
    if (!f) return;

    char line[160];
    while (fgets(line, sizeof(line), f)) {
        char *p = trim(line);
        if (!*p || *p == '#') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        apply(trim(p), trim(eq + 1));
    }
    fclose(f);
    ESP_LOGI(TAG, "loaded %s", APP_CONFIG_FILE);
}

void app_config_load(void)
{
    strlcpy(g_config.wifi_ssid,   CONFIG_RTK_WIFI_SSID,      sizeof(g_config.wifi_ssid));
    strlcpy(g_config.wifi_pass,   CONFIG_RTK_WIFI_PASSWORD,  sizeof(g_config.wifi_pass));
    strlcpy(g_config.ntrip_host,  CONFIG_RTK_NTRIP_HOST,     sizeof(g_config.ntrip_host));
    strlcpy(g_config.ntrip_mount, CONFIG_RTK_NTRIP_MOUNT,    sizeof(g_config.ntrip_mount));
    strlcpy(g_config.ntrip_user,  CONFIG_RTK_NTRIP_USER,     sizeof(g_config.ntrip_user));
    strlcpy(g_config.ntrip_pass,  CONFIG_RTK_NTRIP_PASSWORD, sizeof(g_config.ntrip_pass));
    g_config.ntrip_port     = CONFIG_RTK_NTRIP_PORT;
    g_config.ntrip_version  = CONFIG_RTK_NTRIP_VERSION;
    g_config.gga_interval_s = CONFIG_RTK_NTRIP_GGA_INTERVAL;

    if (storage_is_mounted()) load_file();

    ESP_LOGI(TAG, "wifi '%s', ntrip %s:%u/%s (v%u, user '%s'), gga every %us",
             g_config.wifi_ssid, g_config.ntrip_host, g_config.ntrip_port, g_config.ntrip_mount,
             g_config.ntrip_version, g_config.ntrip_user, g_config.gga_interval_s);
}
