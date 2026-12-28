#pragma once

#include <stdint.h>
#include "esp_err.h"

typedef enum {
    NTRIP_DISABLED,     // no caster configured
    NTRIP_WAIT_WIFI,
    NTRIP_CONNECTING,
    NTRIP_CONNECTED,    // caster accepted the request, no data yet (VRS waits for GGA)
    NTRIP_STREAMING,
    NTRIP_ERROR,        // see message; will retry
} ntrip_state_t;

typedef struct {
    ntrip_state_t state;
    char     message[48];
    uint32_t bytes_total;
    int64_t  last_data_us;  // esp_timer time of the last correction bytes, 0 = never
    uint32_t reconnects;
} ntrip_status_t;

// Starts the NTRIP client task using g_config. Corrections are written to the GNSS UART.
esp_err_t ntrip_start(void);

void ntrip_get_status(ntrip_status_t *out);
const char *ntrip_state_str(ntrip_state_t state);
