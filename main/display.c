#include "display.h"

#include <math.h>
#include <stdio.h>
#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_RTK_LCD_ENABLE

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lvgl_port.h"
#if CONFIG_RTK_LCD_ST7735
#include "esp_lcd_st7735.h"
#endif
#include "esp_timer.h"
#include "gnss.h"
#include "logger.h"
#include "ntrip.h"
#include "storage.h"
#include "wifi.h"

#define LCD_HOST        SPI2_HOST
#define LCD_DRAW_LINES  40
#define FRESH_US        (3 * 1000000LL)
// NTRIP label colour by age of the last correction data while streaming
#define NTRIP_OK_US     (3 * 1000000LL)     // up to this: green (caster sends every 1 s)
#define NTRIP_LATE_US   (10 * 1000000LL)    // up to this: yellow; older: red

#define COLOR_OK        0x20C020
#define COLOR_LATE      0xD0C000
#define COLOR_BUSY      0xE07000
#define COLOR_ERROR     0xE03030
#define COLOR_IDLE      0xA0A0A0
#define DEG             "\xC2\xB0"      // UTF-8 degree sign (present in LVGL's Montserrat)

// Kconfig bools are undefined when off; turn them into 0/1
#ifdef CONFIG_RTK_LCD_SWAP_XY
#define LCD_SWAP_XY 1
#else
#define LCD_SWAP_XY 0
#endif
#ifdef CONFIG_RTK_LCD_MIRROR_X
#define LCD_MIRROR_X 1
#else
#define LCD_MIRROR_X 0
#endif
#ifdef CONFIG_RTK_LCD_MIRROR_Y
#define LCD_MIRROR_Y 1
#else
#define LCD_MIRROR_Y 0
#endif
#ifdef CONFIG_RTK_LCD_INVERT_COLORS
#define LCD_INVERT 1
#else
#define LCD_INVERT 0
#endif
#ifdef CONFIG_RTK_LCD_BGR
#define LCD_RGB_ORDER LCD_RGB_ELEMENT_ORDER_BGR
#else
#define LCD_RGB_ORDER LCD_RGB_ELEMENT_ORDER_RGB
#endif

#if CONFIG_RTK_LCD_ST7735
#define LCD_NEW_PANEL esp_lcd_new_panel_st7735
#define LCD_NAME      "ST7735"
#else
#define LCD_NEW_PANEL esp_lcd_new_panel_st7789
#define LCD_NAME      "ST7789"
#endif

// Compact layout for small panels such as the TTGO T-TS 128x160
#if CONFIG_RTK_LCD_H_RES < 200
#define COMPACT     1
#define FONT_SMALL  lv_font_montserrat_10
#define FONT_VALUE  lv_font_montserrat_12
#define FONT_FIX    lv_font_montserrat_16
#define UI_PAD      2
#define UI_ROW_PAD  1
#define TOP_H       12      // top bar height = WiFi bar height
#define WIFI_BAR_W  3
#define WIFI_BAR_GAP 1
#define NTRIP_W     64
#else
#define COMPACT     0
#define FONT_SMALL  lv_font_montserrat_14
#define FONT_VALUE  lv_font_montserrat_20
#define FONT_FIX    lv_font_montserrat_28
#define UI_PAD      4
#define UI_ROW_PAD  2
#define TOP_H       16
#define WIFI_BAR_W  4
#define WIFI_BAR_GAP 2
#define NTRIP_W     140
#endif
#define WIFI_BARS   5
// A compact panel with >= 160 rows has room for larger accuracy text and two status lines
#define COMPACT_TALL (COMPACT && CONFIG_RTK_LCD_V_RES >= 160)
// Horizontal and vertical accuracy on separate lines (not enough rows on 128x128)
#define ACC_SPLIT    (!COMPACT || COMPACT_TALL)

static const char *TAG = "display";

static bool s_ready;
static lv_obj_t *s_fix, *s_lat, *s_lon, *s_alt, *s_acc_h, *s_acc_v, *s_info, *s_track;
// Top bar: each part has a fixed position, so changing text widths never shift the others
static lv_obj_t *s_wifi_bar[WIFI_BARS], *s_ntrip, *s_sd;
static int s_wifi_shown = -1;   // bars currently lit, -1 = not drawn yet
static int s_sd_shown = -1;
static uint32_t s_ntrip_color_shown = COLOR_IDLE;  // set at creation
#if CONFIG_RTK_LCD_BUTTON_BAR
#define REC_DOT_SIZE    6       // ~60 % of the 10 px label text
#define REC_SHIFT_X     6       // REC group sits a little right of the cell centre
static lv_obj_t *s_btn_rec, *s_rec_dot;
#endif

static lv_obj_t *add_label(lv_obj_t *parent, const lv_font_t *font)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_label_set_text(l, "");
    return l;
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_pad_all(scr, UI_PAD, 0);
    lv_obj_set_style_pad_row(scr, UI_ROW_PAD, 0);
    lv_obj_set_flex_flow(scr, LV_FLEX_FLOW_COLUMN);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *top = lv_obj_create(scr);
    lv_obj_remove_style_all(top);
    lv_obj_remove_flag(top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(top, lv_pct(100), TOP_H);

    for (int i = 0; i < WIFI_BARS; i++) {   // bottom-aligned, increasing height
        int h = (i + 1) * TOP_H / WIFI_BARS;
        lv_obj_t *bar = lv_obj_create(top);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, WIFI_BAR_W, h);
        lv_obj_set_pos(bar, i * (WIFI_BAR_W + WIFI_BAR_GAP), TOP_H - h);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        s_wifi_bar[i] = bar;
    }

    s_ntrip = add_label(top, &FONT_SMALL);
    lv_obj_set_width(s_ntrip, NTRIP_W);
    lv_obj_set_style_text_align(s_ntrip, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s_ntrip, lv_color_hex(COLOR_IDLE), 0);
    lv_obj_align(s_ntrip, LV_ALIGN_CENTER, 0, 0);

    s_sd = lv_label_create(top);
    lv_obj_set_style_text_font(s_sd, &FONT_SMALL, 0);
    lv_label_set_text(s_sd, "SD");
    lv_obj_align(s_sd, LV_ALIGN_RIGHT_MID, 0, 0);

    s_fix = add_label(scr, &FONT_FIX);
    lv_obj_set_style_bg_opa(s_fix, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_fix, 4, 0);
    lv_obj_set_style_pad_ver(s_fix, UI_PAD, 0);
    lv_obj_set_style_text_align(s_fix, LV_TEXT_ALIGN_CENTER, 0);

    s_lat = add_label(scr, &FONT_VALUE);
    s_lon = add_label(scr, &FONT_VALUE);
    s_alt = add_label(scr, &FONT_VALUE);
    s_acc_h = add_label(scr, ACC_SPLIT ? &FONT_VALUE : &FONT_SMALL);
    s_acc_v = ACC_SPLIT ? add_label(scr, &FONT_VALUE) : NULL;
    s_info = add_label(scr, &FONT_SMALL);
    s_track = add_label(scr, &FONT_SMALL);
    lv_obj_set_style_margin_top(s_track, COMPACT ? 2 : UI_PAD, 0);   // a little air above the recording line

#if CONFIG_RTK_LCD_BUTTON_BAR
    // One label above each button: left, middle, right. Floating, so the column layout ignores it.
    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_remove_style_all(bar);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(bar, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x202020), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_ver(bar, 1, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);

    // Left cell: red record dot + label, centred as a group and nudged right
    lv_obj_t *rec = lv_obj_create(bar);
    lv_obj_remove_style_all(rec);
    lv_obj_remove_flag(rec, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(rec, lv_pct(33), LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(rec, 1);
    lv_obj_set_flex_flow(rec, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(rec, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(rec, REC_SHIFT_X, 0);
    lv_obj_set_style_pad_column(rec, 3, 0);

    s_rec_dot = lv_obj_create(rec);
    lv_obj_remove_style_all(s_rec_dot);
    lv_obj_set_size(s_rec_dot, REC_DOT_SIZE, REC_DOT_SIZE);
    lv_obj_set_style_radius(s_rec_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_rec_dot, lv_color_hex(0xFF3030), 0);
    lv_obj_set_style_bg_opa(s_rec_dot, LV_OPA_COVER, 0);

    s_btn_rec = add_label(rec, &FONT_SMALL);
    lv_obj_set_width(s_btn_rec, LV_SIZE_CONTENT);
    lv_label_set_text(s_btn_rec, "REC");

    // Middle and right buttons: no function yet
    for (int i = 0; i < 2; i++) {
        lv_obj_t *l = add_label(bar, &FONT_SMALL);
        lv_obj_set_width(l, lv_pct(33));
        lv_obj_set_flex_grow(l, 1);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(0xA0A0A0), 0);
        lv_label_set_text(l, "-");
    }
#endif
}

static lv_color_t fix_color(int quality)
{
    switch (quality) {
    case 4:  return lv_color_hex(0x00A000);    // RTK fixed
    case 5:  return lv_color_hex(0xD07000);    // RTK float
    case 2:  return lv_color_hex(0x908000);    // DGPS
    case 1:  return lv_color_hex(0x2060C0);    // autonomous
    default: return lv_color_hex(0xB00000);
    }
}

// Number of lit WiFi bars: 0 = not connected
static int wifi_bars(void)
{
    if (!wifi_is_connected()) return 0;
    int rssi = wifi_get_rssi();
    if (rssi == 0) return 1;            // connected, RSSI not available
    if (rssi >= -55) return 5;
    if (rssi >= -65) return 4;
    if (rssi >= -72) return 3;
    if (rssi >= -80) return 2;
    return 1;
}

static void update_top_bar(int bars, const char *ntrip, uint32_t ntrip_color, bool sd)
{
    if (bars != s_wifi_shown) {
        static const uint32_t level_color[WIFI_BARS + 1] = {
            0x404040, 0xD02020, 0xE07000, 0xD0C000, 0x20B020, 0x20B020,
        };
        for (int i = 0; i < WIFI_BARS; i++) {
            lv_color_t c = lv_color_hex(i < bars ? level_color[bars] : 0x404040);
            lv_obj_set_style_bg_color(s_wifi_bar[i], c, 0);
        }
        s_wifi_shown = bars;
    }
    lv_label_set_text(s_ntrip, ntrip);
    if (ntrip_color != s_ntrip_color_shown) {
        lv_obj_set_style_text_color(s_ntrip, lv_color_hex(ntrip_color), 0);
        s_ntrip_color_shown = ntrip_color;
    }
    if ((int)sd != s_sd_shown) {
        lv_obj_set_style_text_color(s_sd, lv_color_hex(sd ? COLOR_OK : COLOR_ERROR), 0);
        s_sd_shown = sd;
    }
}

// Formats the NTRIP label and returns its colour: green = corrections arriving
// on time, yellow = streaming but late, orange = connecting / waiting,
// red = error, corrections too old or no caster configured.
static uint32_t format_ntrip(char *buf, size_t len, const ntrip_status_t *n, int64_t now)
{
    const char *p = COMPACT ? "N" : "NTRIP ";
    switch (n->state) {
    case NTRIP_STREAMING: {
        int64_t age = now - n->last_data_us;
        snprintf(buf, len, "%s%.1fs", p, age / 1e6);
        return age <= NTRIP_OK_US ? COLOR_OK : age <= NTRIP_LATE_US ? COLOR_LATE : COLOR_ERROR;
    }
    case NTRIP_CONNECTING: snprintf(buf, len, "%sconn", p); return COLOR_BUSY;
    case NTRIP_CONNECTED:  snprintf(buf, len, "%swait", p); return COLOR_BUSY;
    case NTRIP_ERROR:      snprintf(buf, len, "%serr", p);  return COLOR_ERROR;
    case NTRIP_DISABLED:   snprintf(buf, len, "%soff", p);  return COLOR_ERROR;  // a caster is expected
    default:               snprintf(buf, len, "%s--", p);   return COLOR_BUSY;  // waiting for WiFi
    }
}

void display_refresh(void)
{
    if (!s_ready) return;

    gnss_state_t g;
    ntrip_status_t n;
    logger_status_t l;
    gnss_get_state(&g);
    ntrip_get_status(&n);
    logger_get_status(&l);

    int64_t now = esp_timer_get_time();
    bool gga_fresh = g.have_gga && now - g.gga_time_us < FRESH_US;
    bool epe_fresh = g.have_epe && now - g.epe_time_us < FRESH_US;
    int quality = gga_fresh ? g.gga.quality : 0;

    char buf[96], ntrip[24];
    int bars = wifi_bars();
    uint32_t ntrip_color = format_ntrip(ntrip, sizeof(ntrip), &n, now);

    if (!lvgl_port_lock(100)) return;

    update_top_bar(bars, ntrip, ntrip_color, storage_is_mounted());

    lv_label_set_text(s_fix, gga_fresh ? gnss_quality_str(quality) : "NO DATA");
    lv_obj_set_style_bg_color(s_fix, fix_color(quality), 0);

    if (gga_fresh && g.gga.has_position) {
        snprintf(buf, sizeof(buf), "%c %.8f" DEG, g.gga.lat >= 0 ? 'N' : 'S', fabs(g.gga.lat));
        lv_label_set_text(s_lat, buf);
        snprintf(buf, sizeof(buf), "%c %.8f" DEG, g.gga.lon >= 0 ? 'E' : 'W', fabs(g.gga.lon));
        lv_label_set_text(s_lon, buf);
        snprintf(buf, sizeof(buf), "Alt %.3f m", g.gga.alt_msl);
        lv_label_set_text(s_alt, buf);
    } else {
        lv_label_set_text(s_lat, "--");
        lv_label_set_text(s_lon, "--");
        lv_label_set_text(s_alt, "Alt --");
    }

    bool acc_ok = epe_fresh && quality > 0;
    float acc_h = g.epe.h;
    float acc_v = fabsf(g.epe.down);
    if (ACC_SPLIT) {
        if (acc_ok) {
            snprintf(buf, sizeof(buf), "H %.3f m", acc_h);
            lv_label_set_text(s_acc_h, buf);
            snprintf(buf, sizeof(buf), "V %.3f m", acc_v);
            lv_label_set_text(s_acc_v, buf);
        } else {
            lv_label_set_text(s_acc_h, "H --");
            lv_label_set_text(s_acc_v, "V --");
        }
    } else if (acc_ok) {
        snprintf(buf, sizeof(buf), "H%.3f V%.3f m", acc_h, acc_v);
        lv_label_set_text(s_acc_h, buf);
    } else {
        lv_label_set_text(s_acc_h, "H --  V --");
    }

    if (gga_fresh) {
        char age[12] = "-";
        if (g.gga.diff_age >= 0) snprintf(age, sizeof(age), "%.1fs", g.gga.diff_age);
        snprintf(buf, sizeof(buf), COMPACT ? "Sat %d HDOP %.1f %s" : "Sats %d  HDOP %.1f  Age %s",
                 g.gga.num_sats, g.gga.hdop, age);
        lv_label_set_text(s_info, buf);
    } else {
        lv_label_set_text(s_info, "");
    }

    if (l.recording) {
        uint32_t secs = (uint32_t)((now - l.start_us) / 1000000);
        unsigned pct = l.points ? (unsigned)(100ULL * l.fixed_points / l.points) : 0;
        unsigned long hh = secs / 3600, mm = secs / 60 % 60, ss = secs % 60;
        if (COMPACT) {   // one line only: no room for the file name (it is in the console log)
            snprintf(buf, sizeof(buf), "REC %02lu:%02lu:%02lu %u%% fix", hh, mm, ss, pct);
        } else {
            snprintf(buf, sizeof(buf), "REC %s\n%02lu:%02lu:%02lu  %lu pts  %u%% fixed", l.filename, hh, mm, ss,
                     (unsigned long)l.points, pct);
        }
        lv_obj_set_style_text_color(s_track, lv_color_hex(0xFF4040), 0);
    } else {
        if (l.error[0]) snprintf(buf, sizeof(buf), "Error: %s", l.error);
        else snprintf(buf, sizeof(buf), "Press REC to record");
        lv_obj_set_style_text_color(s_track, lv_color_hex(0xA0A0A0), 0);
    }
    lv_label_set_text(s_track, buf);

#if CONFIG_RTK_LCD_BUTTON_BAR
    lv_label_set_text(s_btn_rec, l.recording ? "STOP" : "REC");
    lv_obj_set_style_text_color(s_btn_rec, l.recording ? lv_color_hex(0xFF4040) : lv_color_white(), 0);
    lv_obj_set_style_radius(s_rec_dot, l.recording ? 0 : LV_RADIUS_CIRCLE, 0);   // dot = record, square = stop
#endif

    lvgl_port_unlock();
}

esp_err_t display_start(void)
{
#if CONFIG_RTK_LCD_BL_GPIO >= 0
    const gpio_config_t bl = {.pin_bit_mask = 1ULL << CONFIG_RTK_LCD_BL_GPIO, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&bl);
    gpio_set_level(CONFIG_RTK_LCD_BL_GPIO, !CONFIG_RTK_LCD_BL_ON_LEVEL);
#endif

    const spi_bus_config_t bus = {
        .sclk_io_num = CONFIG_RTK_LCD_SCLK_GPIO,
        .mosi_io_num = CONFIG_RTK_LCD_MOSI_GPIO,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = CONFIG_RTK_LCD_H_RES * LCD_DRAW_LINES * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "spi bus");

    esp_lcd_panel_io_handle_t io;
    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = CONFIG_RTK_LCD_DC_GPIO,
        .cs_gpio_num = CONFIG_RTK_LCD_CS_GPIO,
        .pclk_hz = CONFIG_RTK_LCD_PCLK_MHZ * 1000 * 1000,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &io), TAG, "panel io");

    esp_lcd_panel_handle_t panel;
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = CONFIG_RTK_LCD_RST_GPIO,
        .rgb_ele_order = LCD_RGB_ORDER,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(LCD_NEW_PANEL(io, &panel_cfg, &panel), TAG, "panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "init");
    esp_lcd_panel_invert_color(panel, LCD_INVERT);
    esp_lcd_panel_set_gap(panel, CONFIG_RTK_LCD_GAP_X, CONFIG_RTK_LCD_GAP_Y);
    esp_lcd_panel_disp_on_off(panel, true);

    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    lvgl_cfg.task_stack = 6144;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&lvgl_cfg), TAG, "lvgl port");

    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = CONFIG_RTK_LCD_H_RES * LCD_DRAW_LINES,
        .double_buffer = true,
        .hres = LCD_SWAP_XY ? CONFIG_RTK_LCD_V_RES : CONFIG_RTK_LCD_H_RES,
        .vres = LCD_SWAP_XY ? CONFIG_RTK_LCD_H_RES : CONFIG_RTK_LCD_V_RES,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,
        .rotation = {
            .swap_xy = LCD_SWAP_XY,
            .mirror_x = LCD_MIRROR_X,
            .mirror_y = LCD_MIRROR_Y,
        },
        .flags = {
            .buff_dma = true,
            .swap_bytes = true,     // SPI panels expect big-endian RGB565
        },
    };
    if (!lvgl_port_add_disp(&disp_cfg)) return ESP_FAIL;

    lvgl_port_lock(0);
    build_ui();
    lvgl_port_unlock();

#if CONFIG_RTK_LCD_BL_GPIO >= 0
    gpio_set_level(CONFIG_RTK_LCD_BL_GPIO, CONFIG_RTK_LCD_BL_ON_LEVEL);
#endif
    s_ready = true;
    ESP_LOGI(TAG, LCD_NAME " %dx%d ready", CONFIG_RTK_LCD_H_RES, CONFIG_RTK_LCD_V_RES);
    return ESP_OK;
}

#else  // !CONFIG_RTK_LCD_ENABLE

esp_err_t display_start(void)
{
    return ESP_OK;
}

void display_refresh(void)
{
}

#endif
