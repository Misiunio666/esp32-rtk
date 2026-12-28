#pragma once

#include "esp_err.h"

// Initialises the ST7735 / ST7789 panel and LVGL and builds the status screen.
esp_err_t display_start(void);

// Pulls the current GNSS / NTRIP / logger state into the UI. Call periodically.
void display_refresh(void);
