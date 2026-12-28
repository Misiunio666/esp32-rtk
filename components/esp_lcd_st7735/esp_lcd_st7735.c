#include "esp_lcd_st7735.h"

#include <stdlib.h>
#include <sys/cdefs.h>
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_lcd_panel_commands.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "st7735";

// ST7735-specific commands
#define ST7735_FRMCTR1 0xB1
#define ST7735_FRMCTR2 0xB2
#define ST7735_FRMCTR3 0xB3
#define ST7735_INVCTR  0xB4
#define ST7735_PWCTR1  0xC0
#define ST7735_PWCTR2  0xC1
#define ST7735_PWCTR3  0xC2
#define ST7735_PWCTR4  0xC3
#define ST7735_PWCTR5  0xC4
#define ST7735_VMCTR1  0xC5
#define ST7735_GMCTRP1 0xE0
#define ST7735_GMCTRN1 0xE1

typedef struct {
    uint8_t cmd;
    uint8_t data[16];
    uint8_t len;
    uint8_t delay_ms;
} init_cmd_t;

// Common "red/green tab" power, frame rate and gamma setup
static const init_cmd_t s_init_cmds[] = {
    {ST7735_FRMCTR1, {0x01, 0x2C, 0x2D}, 3, 0},
    {ST7735_FRMCTR2, {0x01, 0x2C, 0x2D}, 3, 0},
    {ST7735_FRMCTR3, {0x01, 0x2C, 0x2D, 0x01, 0x2C, 0x2D}, 6, 0},
    {ST7735_INVCTR,  {0x07}, 1, 0},
    {ST7735_PWCTR1,  {0xA2, 0x02, 0x84}, 3, 0},
    {ST7735_PWCTR2,  {0xC5}, 1, 0},
    {ST7735_PWCTR3,  {0x0A, 0x00}, 2, 0},
    {ST7735_PWCTR4,  {0x8A, 0x2A}, 2, 0},
    {ST7735_PWCTR5,  {0x8A, 0xEE}, 2, 0},
    {ST7735_VMCTR1,  {0x0E}, 1, 0},
    {ST7735_GMCTRP1, {0x02, 0x1C, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2D,
                      0x29, 0x25, 0x2B, 0x39, 0x00, 0x01, 0x03, 0x10}, 16, 0},
    {ST7735_GMCTRN1, {0x03, 0x1D, 0x07, 0x06, 0x2E, 0x2C, 0x29, 0x2D,
                      0x2E, 0x2E, 0x37, 0x3F, 0x00, 0x00, 0x02, 0x10}, 16, 0},
    {LCD_CMD_NORON,  {0}, 0, 10},
};

typedef struct {
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    int reset_gpio_num;
    bool reset_level;
    int x_gap;
    int y_gap;
    uint8_t madctl_val;
} st7735_panel_t;

static esp_err_t tx_madctl(st7735_panel_t *p)
{
    return esp_lcd_panel_io_tx_param(p->io, LCD_CMD_MADCTL, (uint8_t[]){p->madctl_val}, 1);
}

static esp_err_t panel_del(esp_lcd_panel_t *panel)
{
    st7735_panel_t *p = __containerof(panel, st7735_panel_t, base);
    if (p->reset_gpio_num >= 0) gpio_reset_pin(p->reset_gpio_num);
    free(p);
    return ESP_OK;
}

static esp_err_t panel_reset(esp_lcd_panel_t *panel)
{
    st7735_panel_t *p = __containerof(panel, st7735_panel_t, base);
    if (p->reset_gpio_num >= 0) {
        gpio_set_level(p->reset_gpio_num, p->reset_level);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(p->reset_gpio_num, !p->reset_level);
        vTaskDelay(pdMS_TO_TICKS(120));
    } else {
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(p->io, LCD_CMD_SWRESET, NULL, 0), TAG, "swreset");
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    return ESP_OK;
}

static esp_err_t panel_init(esp_lcd_panel_t *panel)
{
    st7735_panel_t *p = __containerof(panel, st7735_panel_t, base);

    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(p->io, LCD_CMD_SLPOUT, NULL, 0), TAG, "slpout");
    vTaskDelay(pdMS_TO_TICKS(120));

    for (size_t i = 0; i < sizeof(s_init_cmds) / sizeof(s_init_cmds[0]); i++) {
        const init_cmd_t *c = &s_init_cmds[i];
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(p->io, c->cmd, c->len ? c->data : NULL, c->len), TAG,
                            "init cmd 0x%02X", c->cmd);
        if (c->delay_ms) vTaskDelay(pdMS_TO_TICKS(c->delay_ms));
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(p->io, LCD_CMD_COLMOD, (uint8_t[]){0x05}, 1), TAG, "colmod");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(p->io, LCD_CMD_INVOFF, NULL, 0), TAG, "invoff");
    return tx_madctl(p);
}

static esp_err_t panel_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start, int x_end, int y_end,
                                   const void *color_data)
{
    st7735_panel_t *p = __containerof(panel, st7735_panel_t, base);
    x_start += p->x_gap;
    x_end += p->x_gap;
    y_start += p->y_gap;
    y_end += p->y_gap;

    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(p->io, LCD_CMD_CASET, (uint8_t[]){
        (x_start >> 8) & 0xFF, x_start & 0xFF, ((x_end - 1) >> 8) & 0xFF, (x_end - 1) & 0xFF,
    }, 4), TAG, "caset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(p->io, LCD_CMD_RASET, (uint8_t[]){
        (y_start >> 8) & 0xFF, y_start & 0xFF, ((y_end - 1) >> 8) & 0xFF, (y_end - 1) & 0xFF,
    }, 4), TAG, "raset");
    size_t len = (size_t)(x_end - x_start) * (y_end - y_start) * 2;
    return esp_lcd_panel_io_tx_color(p->io, LCD_CMD_RAMWR, color_data, len);
}

static esp_err_t panel_invert_color(esp_lcd_panel_t *panel, bool invert)
{
    st7735_panel_t *p = __containerof(panel, st7735_panel_t, base);
    return esp_lcd_panel_io_tx_param(p->io, invert ? LCD_CMD_INVON : LCD_CMD_INVOFF, NULL, 0);
}

static esp_err_t panel_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y)
{
    st7735_panel_t *p = __containerof(panel, st7735_panel_t, base);
    p->madctl_val = (p->madctl_val & ~(LCD_CMD_MX_BIT | LCD_CMD_MY_BIT)) |
                    (mirror_x ? LCD_CMD_MX_BIT : 0) | (mirror_y ? LCD_CMD_MY_BIT : 0);
    return tx_madctl(p);
}

static esp_err_t panel_swap_xy(esp_lcd_panel_t *panel, bool swap)
{
    st7735_panel_t *p = __containerof(panel, st7735_panel_t, base);
    p->madctl_val = (p->madctl_val & ~LCD_CMD_MV_BIT) | (swap ? LCD_CMD_MV_BIT : 0);
    return tx_madctl(p);
}

static esp_err_t panel_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap)
{
    st7735_panel_t *p = __containerof(panel, st7735_panel_t, base);
    p->x_gap = x_gap;
    p->y_gap = y_gap;
    return ESP_OK;
}

static esp_err_t panel_disp_on_off(esp_lcd_panel_t *panel, bool on)
{
    st7735_panel_t *p = __containerof(panel, st7735_panel_t, base);
    return esp_lcd_panel_io_tx_param(p->io, on ? LCD_CMD_DISPON : LCD_CMD_DISPOFF, NULL, 0);
}

esp_err_t esp_lcd_new_panel_st7735(const esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *cfg,
                                   esp_lcd_panel_handle_t *ret_panel)
{
    ESP_RETURN_ON_FALSE(io && cfg && ret_panel, ESP_ERR_INVALID_ARG, TAG, "invalid argument");
    ESP_RETURN_ON_FALSE(cfg->bits_per_pixel == 16, ESP_ERR_NOT_SUPPORTED, TAG, "only RGB565 supported");

    st7735_panel_t *p = calloc(1, sizeof(*p));
    ESP_RETURN_ON_FALSE(p, ESP_ERR_NO_MEM, TAG, "no mem");

    if (cfg->reset_gpio_num >= 0) {
        const gpio_config_t io_conf = {
            .mode = GPIO_MODE_OUTPUT,
            .pin_bit_mask = 1ULL << cfg->reset_gpio_num,
        };
        esp_err_t err = gpio_config(&io_conf);
        if (err != ESP_OK) {
            free(p);
            return err;
        }
    }

    p->io = io;
    p->reset_gpio_num = cfg->reset_gpio_num;
    p->reset_level = cfg->flags.reset_active_high;
    p->madctl_val = cfg->rgb_ele_order == LCD_RGB_ELEMENT_ORDER_BGR ? LCD_CMD_BGR_BIT : 0;

    p->base.del = panel_del;
    p->base.reset = panel_reset;
    p->base.init = panel_init;
    p->base.draw_bitmap = panel_draw_bitmap;
    p->base.invert_color = panel_invert_color;
    p->base.mirror = panel_mirror;
    p->base.swap_xy = panel_swap_xy;
    p->base.set_gap = panel_set_gap;
    p->base.disp_on_off = panel_disp_on_off;
    *ret_panel = &p->base;
    return ESP_OK;
}
