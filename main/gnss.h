#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "nmea.h"

#define GNSS_LINE_MAX 256

typedef struct {
    bool       have_gga;
    nmea_gga_t gga;
    int64_t    gga_time_us;     // esp_timer time of the last GGA

    bool       have_rmc;
    nmea_rmc_t rmc;

    bool       have_epe;
    nmea_epe_t epe;
    int64_t    epe_time_us;

    uint32_t   sentences;
    uint32_t   checksum_errors;
} gnss_state_t;

// Installs the UART driver, configures the receiver and starts the reader task.
esp_err_t gnss_start(void);

void gnss_get_state(gnss_state_t *out);

// Copies the most recent GGA with a valid fix (raw, as received, no CRLF).
// Used for the NTRIP upload. Returns false if there has not been a fix yet.
bool gnss_get_last_gga(char *buf, size_t len);

// Forwards RTCM correction data to the receiver.
int gnss_write_rtcm(const uint8_t *data, size_t len);

const char *gnss_quality_str(int quality);
