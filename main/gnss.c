#include "gnss.h"

#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "driver/uart.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "logger.h"

#define GNSS_UART       CONFIG_RTK_GNSS_UART_NUM
#define GNSS_RX_BUF     4096
#define GNSS_TX_BUF     4096    // RTCM bursts are queued here, so writes rarely block
#define GNSS_TASK_STACK 4096
#define GNSS_TASK_PRIO  10
#define CLOCK_RESYNC_US (600 * 1000000LL)

static const char *TAG = "gnss";

static SemaphoreHandle_t s_lock;
static gnss_state_t s_state;
static char s_last_gga[GNSS_LINE_MAX];

static void send_command(const char *body)
{
    char cmd[96];
    size_t len = nmea_build(cmd, sizeof(cmd), body);
    if (!len) return;
    uart_write_bytes(GNSS_UART, cmd, len);
    ESP_LOGI(TAG, "-> %.*s", (int)len - 2, cmd);
}

// Sets the system clock from RMC so SD files get real timestamps (FatFS
// reads time()). Done on the first valid date, then every 10 min.
static void sync_clock(const nmea_rmc_t *rmc)
{
    static int64_t last_sync_us;
    int64_t now = esp_timer_get_time();
    if (last_sync_us && now - last_sync_us < CLOCK_RESYNC_US) return;

    int64_t t = nmea_rmc_unix_time(rmc);
    if (t < 0) return;
    float frac = rmc->time.sec - (int)rmc->time.sec;
    struct timeval tv = { .tv_sec = (time_t)t, .tv_usec = (suseconds_t)(frac * 1e6f) };
    if (settimeofday(&tv, NULL) != 0) return;

    if (!last_sync_us) {
        ESP_LOGI(TAG, "system clock set from GNSS: %04u-%02u-%02u %02u:%02u:%02u UTC",
                 (unsigned)rmc->year, (unsigned)rmc->month, (unsigned)rmc->day,
                 (unsigned)rmc->time.hour, (unsigned)rmc->time.min, (unsigned)rmc->time.sec);
    }
    last_sync_us = now;
}

static void configure_receiver(void)
{
#if CONFIG_RTK_GNSS_ENABLE_EPE
    // LC29H(DA) does not support GST (PAIR062 type 8 is rejected), so use
    // Quectel's $PQTMEPE (version 2) once per fix instead.
    // The receiver replies with $PQTMCFGMSGRATE,OK on success.
    send_command("PQTMCFGMSGRATE,W,PQTMEPE,1,2");
#endif
}

static void handle_line(const char *line, size_t len)
{
    if (!nmea_checksum_ok(line)) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_state.checksum_errors++;
        xSemaphoreGive(s_lock);
        return;
    }

    logger_write_line(line, len);

    switch (nmea_sentence_type(line)) {
    case NMEA_GGA: {
        nmea_gga_t gga;
        if (!nmea_parse_gga(line, &gga)) break;
        logger_count_point(gga.quality);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_state.gga = gga;
        s_state.have_gga = true;
        s_state.gga_time_us = esp_timer_get_time();
        // Keep the last GGA with a fix even after losing it: the caster
        // only needs an approximate position.
        if (gga.quality > 0 && len < sizeof(s_last_gga)) memcpy(s_last_gga, line, len + 1);
        xSemaphoreGive(s_lock);
        break;
    }
    case NMEA_RMC: {
        nmea_rmc_t rmc;
        if (!nmea_parse_rmc(line, &rmc)) break;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_state.rmc = rmc;
        s_state.have_rmc = true;
        xSemaphoreGive(s_lock);
        sync_clock(&rmc);
        break;
    }
    case NMEA_PQTMEPE: {
        nmea_epe_t epe;
        if (!nmea_parse_epe(line, &epe)) break;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_state.epe = epe;
        s_state.have_epe = true;
        s_state.epe_time_us = esp_timer_get_time();
        xSemaphoreGive(s_lock);
        break;
    }
    default:
        // Command acknowledgements / proprietary messages
        if (!strncmp(line, "$PAIR", 5) || !strncmp(line, "$PQTM", 5)) ESP_LOGI(TAG, "<- %s", line);
        break;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.sentences++;
    xSemaphoreGive(s_lock);
}

static void gnss_task(void *arg)
{
    static uint8_t rx[512];
    static char line[GNSS_LINE_MAX];
    size_t pos = 0;
    bool in_line = false;

    configure_receiver();

    for (;;) {
        int n = uart_read_bytes(GNSS_UART, rx, sizeof(rx), pdMS_TO_TICKS(100));
        for (int i = 0; i < n; i++) {
            char c = (char)rx[i];
            if (c == '$') {
                in_line = true;
                pos = 0;
            }
            if (!in_line || c == '\r') continue;
            if (c == '\n') {
                line[pos] = '\0';
                handle_line(line, pos);
                in_line = false;
            } else if (pos < sizeof(line) - 1) {
                line[pos++] = c;
            } else {
                in_line = false;    // overlong garbage, resync on next '$'
            }
        }
    }
}

esp_err_t gnss_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    const uart_config_t cfg = {
        .baud_rate  = CONFIG_RTK_GNSS_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(uart_driver_install(GNSS_UART, GNSS_RX_BUF, GNSS_TX_BUF, 0, NULL, 0), TAG, "uart install");
    ESP_RETURN_ON_ERROR(uart_param_config(GNSS_UART, &cfg), TAG, "uart config");
    ESP_RETURN_ON_ERROR(uart_set_pin(GNSS_UART, CONFIG_RTK_GNSS_TX_GPIO, CONFIG_RTK_GNSS_RX_GPIO,
                                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE), TAG, "uart pins");

    if (xTaskCreate(gnss_task, "gnss", GNSS_TASK_STACK, NULL, GNSS_TASK_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "UART%d @ %d baud, TX=%d RX=%d", GNSS_UART, CONFIG_RTK_GNSS_BAUD,
             CONFIG_RTK_GNSS_TX_GPIO, CONFIG_RTK_GNSS_RX_GPIO);
    return ESP_OK;
}

void gnss_get_state(gnss_state_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_state;
    xSemaphoreGive(s_lock);
}

bool gnss_get_last_gga(char *buf, size_t len)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ok = s_last_gga[0] && strlen(s_last_gga) < len;
    if (ok) strcpy(buf, s_last_gga);
    xSemaphoreGive(s_lock);
    return ok;
}

int gnss_write_rtcm(const uint8_t *data, size_t len)
{
    return uart_write_bytes(GNSS_UART, data, len);
}

const char *gnss_quality_str(int quality)
{
    switch (quality) {
    case 0:  return "NO FIX";
    case 1:  return "GPS";
    case 2:  return "DGPS";
    case 3:  return "PPS";
    case 4:  return "RTK FIXED";
    case 5:  return "RTK FLOAT";
    case 6:  return "DEAD RECK.";
    default: return "?";
    }
}
