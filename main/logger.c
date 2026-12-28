#include "logger.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gnss.h"
#include "storage.h"

#define LOG_RB_SIZE      (16 * 1024)    // ~15 s of full NMEA output
#define LOG_SYNC_US      (5 * 1000000LL)
#define LOG_TASK_STACK   6144
#define LOG_TASK_PRIO    5
#define TRACK_DIR        STORAGE_MOUNT_POINT "/tracks"

static const char *TAG = "logger";

static RingbufHandle_t s_rb;
static SemaphoreHandle_t s_lock;
static volatile bool s_want_recording;
static logger_status_t s_status;
static FILE *s_file;
static char s_iobuf[8192];

static void set_error(const char *msg)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    strlcpy(s_status.error, msg, sizeof(s_status.error));
    xSemaphoreGive(s_lock);
}

static bool make_path(char *path, size_t len)
{
    struct stat sb;
    gnss_state_t st;
    gnss_get_state(&st);

    if (st.have_rmc && st.rmc.year >= 2020) {
        snprintf(path, len, TRACK_DIR "/%04u%02u%02u_%02u%02u%02u.nmea",
                 (unsigned)st.rmc.year, (unsigned)st.rmc.month, (unsigned)st.rmc.day,
                 (unsigned)st.rmc.time.hour, (unsigned)st.rmc.time.min, (unsigned)st.rmc.time.sec);
        if (stat(path, &sb) != 0) return true;
    }
    // No date yet - fall back to a sequence number
    for (int i = 1; i < 10000; i++) {
        snprintf(path, len, TRACK_DIR "/trk%04d.nmea", i);
        if (stat(path, &sb) != 0) return true;
    }
    return false;
}

static void open_track(void)
{
    char path[64];

    if (mkdir(TRACK_DIR, 0775) != 0 && errno != EEXIST) {
        ESP_LOGE(TAG, "mkdir %s: %s", TRACK_DIR, strerror(errno));
    }
    if (!make_path(path, sizeof(path)) || !(s_file = fopen(path, "w"))) {
        ESP_LOGE(TAG, "cannot create track file");
        set_error("cannot create file");
        s_want_recording = false;
        return;
    }
    setvbuf(s_file, s_iobuf, _IOFBF, sizeof(s_iobuf));

    const char *base = strrchr(path, '/');
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.recording = true;
    strlcpy(s_status.filename, base ? base + 1 : path, sizeof(s_status.filename));
    s_status.lines = s_status.points = s_status.fixed_points = s_status.dropped = 0;
    s_status.start_us = esp_timer_get_time();
    s_status.error[0] = '\0';
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "recording to %s", path);
}

static void close_track(void)
{
    fflush(s_file);
    fsync(fileno(s_file));
    fclose(s_file);
    s_file = NULL;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.recording = false;
    ESP_LOGI(TAG, "closed %s: %lu lines, %lu points (%lu fixed), %lu dropped", s_status.filename,
             (unsigned long)s_status.lines, (unsigned long)s_status.points,
             (unsigned long)s_status.fixed_points, (unsigned long)s_status.dropped);
    xSemaphoreGive(s_lock);
}

static void logger_task(void *arg)
{
    int64_t last_sync = 0;

    for (;;) {
        if (s_want_recording && !s_file) {
            open_track();
            last_sync = esp_timer_get_time();
        } else if (!s_want_recording && s_file) {
            close_track();
        }

        size_t size;
        char *item = xRingbufferReceive(s_rb, &size, pdMS_TO_TICKS(200));
        if (item) {
            if (s_file) {
                if (fwrite(item, 1, size, s_file) != size || fwrite("\r\n", 1, 2, s_file) != 2) {
                    ESP_LOGE(TAG, "write failed (card removed?)");
                    set_error("write failed");
                    s_want_recording = false;
                } else {
                    xSemaphoreTake(s_lock, portMAX_DELAY);
                    s_status.lines++;
                    xSemaphoreGive(s_lock);
                }
            }
            vRingbufferReturnItem(s_rb, item);
        }

        // Bound data loss on power cut to a few seconds
        int64_t now = esp_timer_get_time();
        if (s_file && now - last_sync > LOG_SYNC_US) {
            fflush(s_file);
            fsync(fileno(s_file));
            last_sync = now;
        }
    }
}

esp_err_t logger_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_rb = xRingbufferCreate(LOG_RB_SIZE, RINGBUF_TYPE_NOSPLIT);
    if (!s_lock || !s_rb) return ESP_ERR_NO_MEM;
    if (xTaskCreate(logger_task, "logger", LOG_TASK_STACK, NULL, LOG_TASK_PRIO, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t logger_set_recording(bool on)
{
    if (on && !storage_is_mounted()) {
        set_error("no SD card");
        return ESP_ERR_INVALID_STATE;
    }
    s_want_recording = on;
    return ESP_OK;
}

void logger_toggle(void)
{
    logger_set_recording(!s_want_recording);
}

void logger_get_status(logger_status_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_lock);
}

void logger_write_line(const char *line, size_t len)
{
    if (!s_want_recording) return;
    if (xRingbufferSend(s_rb, line, len, 0) != pdTRUE) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_status.dropped++;
        xSemaphoreGive(s_lock);
    }
}

void logger_count_point(int quality)
{
    if (!s_want_recording) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_status.points++;
    if (quality == 4) s_status.fixed_points++;
    xSemaphoreGive(s_lock);
}
