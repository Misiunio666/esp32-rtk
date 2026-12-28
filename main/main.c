#include <stdlib.h>
#include <time.h>
#include "app_config.h"
#include "display.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gnss.h"
#include "logger.h"
#include "ntrip.h"
#include "nvs_flash.h"
#include "storage.h"
#include "wifi.h"

#define LOOP_MS            20
#define DISPLAY_PERIOD_MS  250
#define CONSOLE_PERIOD_MS  5000
#define BUTTON_DEBOUNCE    3        // loops
#define BUTTON_COUNT       3

#ifdef CONFIG_RTK_BUTTON_ACTIVE_LOW
#define BUTTON_ACTIVE_LEVEL 0
#else
#define BUTTON_ACTIVE_LEVEL 1
#endif

// Button 0 toggles recording; the others have no function yet
static const int s_button_gpio[BUTTON_COUNT] = {
    CONFIG_RTK_BUTTON_REC_GPIO, CONFIG_RTK_BUTTON_2_GPIO, CONFIG_RTK_BUTTON_3_GPIO,
};

static const char *TAG = "main";

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

static void init_buttons(void)
{
    for (int i = 0; i < BUTTON_COUNT; i++) {
        int pin = s_button_gpio[i];
        if (pin < 0) continue;
        // Input-only pins (GPIO 34-39 on the classic ESP32) have no internal pulls
        bool can_pull = GPIO_IS_VALID_OUTPUT_GPIO(pin);
        const gpio_config_t io = {
            .pin_bit_mask = 1ULL << pin,
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = can_pull && BUTTON_ACTIVE_LEVEL == 0,
            .pull_down_en = can_pull && BUTTON_ACTIVE_LEVEL == 1,
        };
        gpio_config(&io);
    }
}

static void on_button(int index)
{
    if (index == 0) {
        logger_toggle();
    } else {
        ESP_LOGI(TAG, "button %d (GPIO%d) pressed - no function assigned", index + 1, s_button_gpio[index]);
    }
}

static void log_status(void)
{
    gnss_state_t g;
    ntrip_status_t n;
    logger_status_t l;
    gnss_get_state(&g);
    ntrip_get_status(&n);
    logger_get_status(&l);

    ESP_LOGI(TAG, "%s sats=%d hdop=%.1f lat=%.8f lon=%.8f alt=%.3f | ntrip %s %lu B | %s",
             gnss_quality_str(g.have_gga ? g.gga.quality : 0), g.gga.num_sats, g.gga.hdop,
             g.gga.lat, g.gga.lon, g.gga.alt_msl, ntrip_state_str(n.state),
             (unsigned long)n.bytes_total, l.recording ? l.filename : "not recording");
}

void app_main(void)
{
    init_nvs();
    // Clock is set from GNSS later; TZ only affects SD file timestamps
    setenv("TZ", CONFIG_RTK_SD_TIMEZONE, 1);
    tzset();

    // SD first: it may hold rtk.cfg with WiFi / NTRIP settings
    storage_mount();
    app_config_load();

    if (display_start() != ESP_OK) ESP_LOGE(TAG, "display init failed, continuing without it");
    ESP_ERROR_CHECK(logger_start());
    ESP_ERROR_CHECK(gnss_start());
    wifi_start(g_config.wifi_ssid, g_config.wifi_pass);
    ESP_ERROR_CHECK(ntrip_start());
    init_buttons();

    int pressed[BUTTON_COUNT] = {0};
    int64_t last_display = 0, last_console = 0;
    for (;;) {
        for (int i = 0; i < BUTTON_COUNT; i++) {
            if (s_button_gpio[i] < 0) continue;
            if (gpio_get_level(s_button_gpio[i]) == BUTTON_ACTIVE_LEVEL) {
                if (++pressed[i] == BUTTON_DEBOUNCE) on_button(i);
            } else {
                pressed[i] = 0;
            }
        }

        int64_t now_ms = esp_timer_get_time() / 1000;
        if (now_ms - last_display >= DISPLAY_PERIOD_MS) {
            display_refresh();
            last_display = now_ms;
        }
        if (now_ms - last_console >= CONSOLE_PERIOD_MS) {
            log_status();
            last_console = now_ms;
        }
        vTaskDelay(pdMS_TO_TICKS(LOOP_MS));
    }
}
