#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    bool     recording;
    char     filename[40];      // basename of the current/last track
    uint32_t lines;             // NMEA sentences written
    uint32_t points;            // GGA epochs
    uint32_t fixed_points;      // GGA epochs with RTK fixed
    uint32_t dropped;           // lines lost because the buffer was full
    int64_t  start_us;
    char     error[32];
} logger_status_t;

esp_err_t logger_start(void);

// Recording writes every valid NMEA sentence to /sdcard/tracks/<UTC>.nmea
esp_err_t logger_set_recording(bool on);
void logger_toggle(void);
void logger_get_status(logger_status_t *out);

// Called from the GNSS task. Non-blocking.
void logger_write_line(const char *line, size_t len);
void logger_count_point(int quality);
