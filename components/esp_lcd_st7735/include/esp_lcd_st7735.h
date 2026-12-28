#pragma once

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Create an esp_lcd panel for Sitronix ST7735/ST7735S (e.g. 1.44" 128x128, 1.8" 128x160).
 *
 * Supports 16-bit RGB565 only. Use rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR for most
 * "green tab" modules. With reset_gpio_num = -1 a software reset is used.
 */
esp_err_t esp_lcd_new_panel_st7735(const esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *panel_dev_config,
                                   esp_lcd_panel_handle_t *ret_panel);

#ifdef __cplusplus
}
#endif
