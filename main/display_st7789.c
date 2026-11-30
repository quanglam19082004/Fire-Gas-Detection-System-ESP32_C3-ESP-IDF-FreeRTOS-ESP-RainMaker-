#include "display_st7789.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "qrcode.h"
#include "app_config.h"

static const char *TAG = "DISPLAY_ST7789";

/* DMA strip buffer: 240 x 24 px RGB565 (~11.5 KB RAM), <= LCD_MAX_TRANSFER_SZ */
#define LCD_DRAW_STRIP_H        24
#define LCD_DRAW_BUF_PIXELS     (LCD_H_RES * LCD_DRAW_STRIP_H)
#define LCD_DRAW_BUF_BYTES      (LCD_DRAW_BUF_PIXELS * sizeof(uint16_t))
#define LCD_MAX_TRANSFER_SZ     (LCD_H_RES * 40 * sizeof(uint16_t))

_Static_assert(LCD_DRAW_BUF_BYTES <= LCD_MAX_TRANSFER_SZ,
               "LCD DMA buffer size must not exceed SPI max_transfer_sz");

/* Convert RGB565 to Big-Endian byte order for SPI LCD transmission */
#define RGB565_BE(c)            ((uint16_t)(((uint16_t)(c) >> 8) | ((uint16_t)(c) << 8)))

/* RGB565 palette */
#define COLOR_BG_DARK           0x0863U  /* Deep slate (#080D18) */
#define COLOR_PANEL_DARK        0x18E4U  /* Card/footer background (#181C20) */
#define COLOR_DIVIDER           0x39E7U  /* Divider gray */
#define COLOR_WHITE             0xFFFFU
#define COLOR_BLACK             0x0000U
#define COLOR_MUTED_TEXT        0xB596U
#define COLOR_CYAN              0x06BFU
#define COLOR_BLUE_RING         0x053DU
#define COLOR_SAFE_GREEN        0x0648U  /* Banner/border green */
#define COLOR_SAFE_TEXT         0x07E0U  /* Bright green text */
#define COLOR_WARN_AMBER        0xFCE0U  /* Warning amber/orange */
#define COLOR_DANGER_RED        0xF800U  /* Bright red */
#define COLOR_DANGER_BANNER     0xD800U  /* Deep red banner */

static esp_lcd_panel_io_handle_t s_io_handle = NULL;
static esp_lcd_panel_handle_t s_panel_handle = NULL;
static uint16_t *s_draw_buf = NULL;
static SemaphoreHandle_t s_dma_done_sem = NULL;
static bool s_dma_pending = false;

typedef enum {
    LCD_MODE_BOOT = 0,
    LCD_MODE_MONITOR,
    LCD_MODE_QR,
    LCD_MODE_WIFI_RESET
} lcd_screen_mode_t;

static bool s_has_rendered_monitor = false;
static lcd_screen_mode_t s_screen_mode = LCD_MODE_BOOT;
static TrangThaiHeThong_t s_last_state;
static char s_last_qr_name[20] = {0};
static char s_last_qr_pop[16] = {0};

/* ========================================================================= *
 * SELF-CONTAINED 5x7 ASCII BITMAP FONT (0x20..0x7F)
 * ========================================================================= */
static const uint8_t s_font5x7[96][5] = {
    {0x00, 0x00, 0x00, 0x00, 0x00}, /* 0x20 ' ' */
    {0x00, 0x00, 0x5F, 0x00, 0x00}, /* 0x21 '!' */
    {0x00, 0x07, 0x00, 0x07, 0x00}, /* 0x22 '"' */
    {0x14, 0x7F, 0x14, 0x7F, 0x14}, /* 0x23 '#' */
    {0x24, 0x2A, 0x7F, 0x2A, 0x12}, /* 0x24 '$' */
    {0x23, 0x13, 0x08, 0x64, 0x62}, /* 0x25 '%' */
    {0x36, 0x49, 0x55, 0x22, 0x50}, /* 0x26 '&' */
    {0x00, 0x05, 0x03, 0x00, 0x00}, /* 0x27 ''' */
    {0x00, 0x1C, 0x22, 0x41, 0x00}, /* 0x28 '(' */
    {0x00, 0x41, 0x22, 0x1C, 0x00}, /* 0x29 ')' */
    {0x14, 0x08, 0x3E, 0x08, 0x14}, /* 0x2A '*' */
    {0x08, 0x08, 0x3E, 0x08, 0x08}, /* 0x2B '+' */
    {0x00, 0x50, 0x30, 0x00, 0x00}, /* 0x2C ',' */
    {0x08, 0x08, 0x08, 0x08, 0x08}, /* 0x2D '-' */
    {0x00, 0x60, 0x60, 0x00, 0x00}, /* 0x2E '.' */
    {0x20, 0x10, 0x08, 0x04, 0x02}, /* 0x2F '/' */
    {0x3E, 0x51, 0x49, 0x45, 0x3E}, /* 0x30 '0' */
    {0x00, 0x42, 0x7F, 0x40, 0x00}, /* 0x31 '1' */
    {0x42, 0x61, 0x51, 0x49, 0x46}, /* 0x32 '2' */
    {0x21, 0x41, 0x45, 0x4B, 0x31}, /* 0x33 '3' */
    {0x18, 0x14, 0x12, 0x7F, 0x10}, /* 0x34 '4' */
    {0x27, 0x45, 0x45, 0x45, 0x39}, /* 0x35 '5' */
    {0x3C, 0x4A, 0x49, 0x49, 0x30}, /* 0x36 '6' */
    {0x01, 0x71, 0x09, 0x05, 0x03}, /* 0x37 '7' */
    {0x36, 0x49, 0x49, 0x49, 0x36}, /* 0x38 '8' */
    {0x06, 0x49, 0x49, 0x29, 0x1E}, /* 0x39 '9' */
    {0x00, 0x36, 0x36, 0x00, 0x00}, /* 0x3A ':' */
    {0x00, 0x56, 0x36, 0x00, 0x00}, /* 0x3B ';' */
    {0x08, 0x14, 0x22, 0x41, 0x00}, /* 0x3C '<' */
    {0x14, 0x14, 0x14, 0x14, 0x14}, /* 0x3D '=' */
    {0x00, 0x41, 0x22, 0x14, 0x08}, /* 0x3E '>' */
    {0x02, 0x01, 0x51, 0x09, 0x06}, /* 0x3F '?' */
    {0x32, 0x49, 0x79, 0x41, 0x3E}, /* 0x40 '@' */
    {0x7E, 0x11, 0x11, 0x11, 0x7E}, /* 0x41 'A' */
    {0x7F, 0x49, 0x49, 0x49, 0x36}, /* 0x42 'B' */
    {0x3E, 0x41, 0x41, 0x41, 0x22}, /* 0x43 'C' */
    {0x7F, 0x41, 0x41, 0x22, 0x1C}, /* 0x44 'D' */
    {0x7F, 0x49, 0x49, 0x49, 0x41}, /* 0x45 'E' */
    {0x7F, 0x09, 0x09, 0x09, 0x01}, /* 0x46 'F' */
    {0x3E, 0x41, 0x49, 0x49, 0x7A}, /* 0x47 'G' */
    {0x7F, 0x08, 0x08, 0x08, 0x7F}, /* 0x48 'H' */
    {0x00, 0x41, 0x7F, 0x41, 0x00}, /* 0x49 'I' */
    {0x20, 0x40, 0x41, 0x3F, 0x01}, /* 0x4A 'J' */
    {0x7F, 0x08, 0x14, 0x22, 0x41}, /* 0x4B 'K' */
    {0x7F, 0x40, 0x40, 0x40, 0x40}, /* 0x4C 'L' */
    {0x7F, 0x02, 0x0C, 0x02, 0x7F}, /* 0x4D 'M' */
    {0x7F, 0x04, 0x08, 0x10, 0x7F}, /* 0x4E 'N' */
    {0x3E, 0x41, 0x41, 0x41, 0x3E}, /* 0x4F 'O' */
    {0x7F, 0x09, 0x09, 0x09, 0x06}, /* 0x50 'P' */
    {0x3E, 0x41, 0x51, 0x21, 0x5E}, /* 0x51 'Q' */
    {0x7F, 0x09, 0x19, 0x29, 0x46}, /* 0x52 'R' */
    {0x46, 0x49, 0x49, 0x49, 0x31}, /* 0x53 'S' */
    {0x01, 0x01, 0x7F, 0x01, 0x01}, /* 0x54 'T' */
    {0x3F, 0x40, 0x40, 0x40, 0x3F}, /* 0x55 'U' */
    {0x1F, 0x20, 0x40, 0x20, 0x1F}, /* 0x56 'V' */
    {0x3F, 0x40, 0x38, 0x40, 0x3F}, /* 0x57 'W' */
    {0x63, 0x14, 0x08, 0x14, 0x63}, /* 0x58 'X' */
    {0x07, 0x08, 0x70, 0x08, 0x07}, /* 0x59 'Y' */
    {0x61, 0x51, 0x49, 0x45, 0x43}, /* 0x5A 'Z' */
    {0x00, 0x7F, 0x41, 0x41, 0x00}, /* 0x5B '[' */
    {0x02, 0x04, 0x08, 0x10, 0x20}, /* 0x5C '\' */
    {0x00, 0x41, 0x41, 0x7F, 0x00}, /* 0x5D ']' */
    {0x04, 0x02, 0x01, 0x02, 0x04}, /* 0x5E '^' */
    {0x40, 0x40, 0x40, 0x40, 0x40}, /* 0x5F '_' */
    {0x00, 0x01, 0x02, 0x04, 0x00}, /* 0x60 '`' */
    {0x20, 0x54, 0x54, 0x54, 0x78}, /* 0x61 'a' */
    {0x7F, 0x48, 0x44, 0x44, 0x38}, /* 0x62 'b' */
    {0x38, 0x44, 0x44, 0x44, 0x20}, /* 0x63 'c' */
    {0x38, 0x44, 0x44, 0x48, 0x7F}, /* 0x64 'd' */
    {0x38, 0x54, 0x54, 0x54, 0x18}, /* 0x65 'e' */
    {0x08, 0x7E, 0x09, 0x01, 0x02}, /* 0x66 'f' */
    {0x0C, 0x52, 0x52, 0x52, 0x3E}, /* 0x67 'g' */
    {0x7F, 0x08, 0x04, 0x04, 0x78}, /* 0x68 'h' */
    {0x00, 0x44, 0x7D, 0x40, 0x00}, /* 0x69 'i' */
    {0x20, 0x40, 0x44, 0x3D, 0x00}, /* 0x6A 'j' */
    {0x7F, 0x10, 0x28, 0x44, 0x00}, /* 0x6B 'k' */
    {0x00, 0x41, 0x7F, 0x40, 0x00}, /* 0x6C 'l' */
    {0x7C, 0x04, 0x18, 0x04, 0x78}, /* 0x6D 'm' */
    {0x7C, 0x08, 0x04, 0x04, 0x78}, /* 0x6E 'n' */
    {0x38, 0x44, 0x44, 0x44, 0x38}, /* 0x6F 'o' */
    {0x7C, 0x14, 0x14, 0x14, 0x08}, /* 0x70 'p' */
    {0x08, 0x14, 0x14, 0x18, 0x7C}, /* 0x71 'q' */
    {0x7C, 0x08, 0x04, 0x04, 0x08}, /* 0x72 'r' */
    {0x48, 0x54, 0x54, 0x54, 0x20}, /* 0x73 's' */
    {0x04, 0x3F, 0x44, 0x40, 0x20}, /* 0x74 't' */
    {0x3C, 0x40, 0x40, 0x20, 0x7C}, /* 0x75 'u' */
    {0x1C, 0x20, 0x40, 0x20, 0x1C}, /* 0x76 'v' */
    {0x3C, 0x40, 0x30, 0x40, 0x3C}, /* 0x77 'w' */
    {0x44, 0x28, 0x10, 0x28, 0x44}, /* 0x78 'x' */
    {0x0C, 0x50, 0x50, 0x50, 0x3C}, /* 0x79 'y' */
    {0x44, 0x64, 0x54, 0x4C, 0x44}, /* 0x7A 'z' */
    {0x00, 0x08, 0x36, 0x41, 0x00}, /* 0x7B '{' */
    {0x00, 0x00, 0x7F, 0x00, 0x00}, /* 0x7C '|' */
    {0x00, 0x41, 0x36, 0x08, 0x00}, /* 0x7D '}' */
    {0x10, 0x08, 0x08, 0x10, 0x08}, /* 0x7E '~' */
    {0x00, 0x06, 0x09, 0x06, 0x00}, /* 0x7F degree */
};

static IRAM_ATTR bool lcd_color_trans_done_cb(esp_lcd_panel_io_handle_t panel_io,
                                              esp_lcd_panel_io_event_data_t *edata,
                                              void *user_ctx)
{
    (void)panel_io;
    (void)edata;
    (void)user_ctx;
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    if (s_dma_done_sem != NULL) {
        xSemaphoreGiveFromISR(s_dma_done_sem, &xHigherPriorityTaskWoken);
    }
    return (xHigherPriorityTaskWoken == pdTRUE);
}

static void lcd_wait_dma(void)
{
    if (s_dma_pending && s_dma_done_sem != NULL) {
        xSemaphoreTake(s_dma_done_sem, pdMS_TO_TICKS(500));
        s_dma_pending = false;
    }
}

static void lcd_flush_rect(int x_start, int y_start, int x_end, int y_end)
{
    if (s_panel_handle == NULL || s_draw_buf == NULL) {
        return;
    }
    if (s_dma_done_sem != NULL) {
        (void)xSemaphoreTake(s_dma_done_sem, 0);
    }
    s_dma_pending = true;
    esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel_handle, x_start, y_start, x_end, y_end, s_draw_buf);
    if (err != ESP_OK) {
        s_dma_pending = false;
    }
}

static void lcd_fill_rect(int x, int y, int w, int h, uint16_t color565)
{
    if (w <= 0 || h <= 0 || s_draw_buf == NULL) {
        return;
    }
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_H_RES) { w = LCD_H_RES - x; }
    if (y + h > LCD_V_RES) { h = LCD_V_RES - y; }
    if (w <= 0 || h <= 0) {
        return;
    }

    int max_rows = (int)(LCD_DRAW_BUF_PIXELS / w);
    if (max_rows <= 0) {
        return;
    }

    uint16_t be_color = RGB565_BE(color565);
    int cur_y = y;
    int rem_h = h;

    while (rem_h > 0) {
        int chunk_h = (rem_h > max_rows) ? max_rows : rem_h;
        int total_px = w * chunk_h;

        lcd_wait_dma();
        for (int i = 0; i < total_px; i++) {
            s_draw_buf[i] = be_color;
        }
        lcd_flush_rect(x, cur_y, x + w, cur_y + chunk_h);

        cur_y += chunk_h;
        rem_h -= chunk_h;
    }
}

static void lcd_draw_rect_border(int x, int y, int w, int h, int thickness, uint16_t color565)
{
    if (w <= 0 || h <= 0 || thickness <= 0) {
        return;
    }
    if (thickness * 2 > w) { thickness = w / 2; }
    if (thickness * 2 > h) { thickness = h / 2; }

    lcd_fill_rect(x, y, w, thickness, color565);
    lcd_fill_rect(x, y + h - thickness, w, thickness, color565);
    lcd_fill_rect(x, y + thickness, thickness, h - 2 * thickness, color565);
    lcd_fill_rect(x + w - thickness, y + thickness, thickness, h - 2 * thickness, color565);
}

static void lcd_draw_text_box(int x, int y, int box_w, int box_h,
                              const char *text, int scale,
                              uint16_t fg565, uint16_t bg565, bool align_center)
{
    if (s_draw_buf == NULL || text == NULL || box_w <= 0 || box_h <= 0 || scale <= 0) {
        return;
    }
    if (x < 0 || y < 0 || x + box_w > LCD_H_RES || y + box_h > LCD_V_RES) {
        return;
    }
    if (box_w * box_h > (int)LCD_DRAW_BUF_PIXELS) {
        return;
    }

    const uint16_t be_fg = RGB565_BE(fg565);
    const uint16_t be_bg = RGB565_BE(bg565);

    lcd_wait_dma();
    int total_px = box_w * box_h;
    for (int i = 0; i < total_px; i++) {
        s_draw_buf[i] = be_bg;
    }

    int len = (int)strlen(text);
    int char_adv = 6 * scale;
    int text_w = (len > 0) ? (len * char_adv - scale) : 0;
    int text_h = 7 * scale;

    int start_x = align_center ? ((box_w - text_w) / 2) : 0;
    int start_y = (box_h - text_h) / 2;
    if (start_x < 0) { start_x = 0; }
    if (start_y < 0) { start_y = 0; }

    for (int idx = 0; idx < len; idx++) {
        uint8_t ch = (uint8_t)text[idx];
        if (ch < 0x20 || ch > 0x7F) {
            ch = '?';
        }
        const uint8_t *glyph = s_font5x7[ch - 0x20];
        int gx = start_x + idx * char_adv;

        for (int col = 0; col < 5; col++) {
            uint8_t bits = glyph[col];
            for (int row = 0; row < 7; row++) {
                if ((bits >> row) & 0x01U) {
                    int px0 = gx + col * scale;
                    int py0 = start_y + row * scale;
                    for (int sy = 0; sy < scale; sy++) {
                        int py = py0 + sy;
                        if (py < 0 || py >= box_h) { continue; }
                        for (int sx = 0; sx < scale; sx++) {
                            int px = px0 + sx;
                            if (px >= 0 && px < box_w) {
                                s_draw_buf[py * box_w + px] = be_fg;
                            }
                        }
                    }
                }
            }
        }
    }

    lcd_flush_rect(x, y, x + box_w, y + box_h);
}

static void lcd_draw_gas_bar(int x, int y, int w, int h, float ppm, float threshold, bool gas_alarm)
{
    if (s_draw_buf == NULL || w <= 4 || h <= 4 || (w * h) > (int)LCD_DRAW_BUF_PIXELS) {
        return;
    }
    if (x < 0 || y < 0 || x + w > LCD_H_RES || y + h > LCD_V_RES) {
        return;
    }

    float safe_thr = (threshold > 0.1f) ? threshold : 5.0f;
    float ratio = ppm / safe_thr;
    if (ratio < 0.0f) { ratio = 0.0f; }
    if (ratio > 1.0f) { ratio = 1.0f; }

    int inner_w = w - 2;
    int fill_w = (int)lroundf(ratio * (float)inner_w);
    if (ppm > 0.05f && fill_w < 2) {
        fill_w = 2;
    }
    if (fill_w > inner_w) {
        fill_w = inner_w;
    }

    uint16_t fill_col565 = COLOR_SAFE_TEXT;
    if (gas_alarm || ratio >= 1.0f) {
        fill_col565 = COLOR_DANGER_RED;
    } else if (ratio >= 0.7f) {
        fill_col565 = COLOR_WARN_AMBER;
    }

    const uint16_t be_border = RGB565_BE(COLOR_DIVIDER);
    const uint16_t be_track = RGB565_BE(COLOR_PANEL_DARK);
    const uint16_t be_fill = RGB565_BE(fill_col565);

    lcd_wait_dma();
    for (int row = 0; row < h; row++) {
        uint16_t *dst = &s_draw_buf[row * w];
        bool is_border_y = (row == 0 || row == h - 1);
        for (int col = 0; col < w; col++) {
            if (is_border_y || col == 0 || col == w - 1) {
                dst[col] = be_border;
            } else {
                dst[col] = ((col - 1) < fill_w) ? be_fill : be_track;
            }
        }
    }
    lcd_flush_rect(x, y, x + w, y + h);
}

static void lcd_draw_monitor_static(void)
{
    /* Body & footer base fills */
    lcd_fill_rect(0, 55, LCD_H_RES, 2, COLOR_DIVIDER);
    lcd_fill_rect(0, 57, LCD_H_RES, 149, COLOR_BG_DARK);
    lcd_fill_rect(12, 98, 216, 1, COLOR_DIVIDER);
    lcd_fill_rect(12, 155, 216, 1, COLOR_DIVIDER);
    lcd_fill_rect(0, 206, LCD_H_RES, 2, COLOR_DIVIDER);
    lcd_fill_rect(0, 208, LCD_H_RES, 32, COLOR_PANEL_DARK);

    /* Static labels inside body & footer */
    lcd_draw_text_box(12, 68,  74, 22, "FLAME:",       2, COLOR_MUTED_TEXT, COLOR_BG_DARK,    false);
    lcd_draw_text_box(12, 106, 52, 22, "GAS:",         2, COLOR_MUTED_TEXT, COLOR_BG_DARK,    false);
    lcd_draw_text_box(142, 218, 90, 14, "1x:CLR 2x:WIFI", 1, COLOR_MUTED_TEXT, COLOR_PANEL_DARK, true);
}

esp_err_t display_st7789_init(void)
{
    s_dma_done_sem = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_dma_done_sem != NULL, ESP_ERR_NO_MEM, TAG, "create dma semaphore failed");

#if (PIN_LCD_BL >= 0)
    gpio_config_t bl_cfg = {
        .pin_bit_mask = (1ULL << PIN_LCD_BL),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bl_cfg), TAG, "config BL GPIO failed");
    gpio_set_level(PIN_LCD_BL, 1);
#endif

    /* 1. Initialize SPI2 bus BEFORE allocating DMA memory */
    const spi_bus_config_t bus_cfg = {
        .sclk_io_num = PIN_LCD_SCLK,
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_MAX_TRANSFER_SZ,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO),
                        TAG, "spi_bus_initialize failed");

    /* 2. Allocate DMA strip buffer (size <= LCD_MAX_TRANSFER_SZ) */
    s_draw_buf = spi_bus_dma_memory_alloc(LCD_SPI_HOST, LCD_DRAW_BUF_BYTES, 0);
    ESP_RETURN_ON_FALSE(s_draw_buf != NULL, ESP_ERR_NO_MEM, TAG, "alloc LCD DMA buffer failed");

    /* 3. Initialize Panel IO SPI (spi_mode = 0 for 8-pin module with CS) */
    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = PIN_LCD_DC,
        .cs_gpio_num = PIN_LCD_CS,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
        .on_color_trans_done = lcd_color_trans_done_cb,
        .user_ctx = NULL,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_HOST, &io_cfg, &s_io_handle),
                        TAG, "esp_lcd_new_panel_io_spi failed");

    /* 4. Create ST7789 panel driver and execute full init sequence */
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ORDER,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(s_io_handle, &panel_cfg, &s_panel_handle),
                        TAG, "esp_lcd_new_panel_st7789 failed");

    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel_handle), TAG, "panel reset failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel_handle), TAG, "panel init failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(s_panel_handle, (LCD_INVERT_COLORS != 0)),
                        TAG, "panel invert_color failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(s_panel_handle, (LCD_MIRROR_X != 0), (LCD_MIRROR_Y != 0)),
                        TAG, "panel mirror failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel_handle, LCD_X_GAP, LCD_Y_GAP),
                        TAG, "panel set_gap failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel_handle, true), TAG, "panel disp on failed");

    ESP_LOGI(TAG, "ST7789 240x240 initialized (SCLK=%d MOSI=%d CS=%d DC=%d RST=%d gap=(%d,%d))",
             PIN_LCD_SCLK, PIN_LCD_MOSI, PIN_LCD_CS, PIN_LCD_DC, PIN_LCD_RST, LCD_X_GAP, LCD_Y_GAP);
    return ESP_OK;
}

void display_st7789_show_boot(uint32_t preheat_ms)
{
    if (s_panel_handle == NULL) {
        return;
    }

    char sub[32];
    unsigned int sec = (unsigned int)((preheat_ms + 999U) / 1000U);
    snprintf(sub, sizeof(sub), "MQ-9 PRE-HEAT %us...", sec);

    s_screen_mode = LCD_MODE_BOOT;
    s_has_rendered_monitor = false;

    lcd_fill_rect(0, 0, LCD_H_RES, LCD_V_RES, COLOR_BG_DARK);
    lcd_draw_rect_border(2, 2, 236, 236, 4, COLOR_BLUE_RING);

    lcd_draw_text_box(16, 36, 208, 24, "FIRE & GAS ALARM",  2, COLOR_CYAN,       COLOR_BG_DARK, true);
    lcd_fill_rect(20, 72, 200, 2, COLOR_DIVIDER);
    lcd_draw_text_box(12, 90, 216, 24, "SYSTEM BOOTING...", 2, COLOR_WHITE,      COLOR_BG_DARK, true);

    /* Highlighted pre-heat status box with progress bar */
    lcd_fill_rect(16, 128, 208, 52, COLOR_PANEL_DARK);
    lcd_draw_rect_border(16, 128, 208, 52, 1, COLOR_WARN_AMBER);
    lcd_draw_text_box(22, 136, 196, 16, sub, 1, COLOR_WARN_AMBER, COLOR_PANEL_DARK, true);
    lcd_fill_rect(28, 160, 184, 10, COLOR_BG_DARK);
    lcd_fill_rect(30, 162, 76,  6,  COLOR_WARN_AMBER);

    lcd_draw_text_box(24, 198, 192, 16, "ST7789 + FREERTOS", 1, COLOR_MUTED_TEXT, COLOR_BG_DARK, true);
}

void display_st7789_render_monitor_frame(void)
{
    s_has_rendered_monitor = false;
    memset(&s_last_state, 0, sizeof(s_last_state));
}

static void lcd_qr_render_cb(esp_qrcode_handle_t qrcode)
{
    if (s_draw_buf == NULL || qrcode == NULL) {
        return;
    }

    const int box_x = 32;
    const int box_y = 24;
    const int box_sz = 176;
    const int qr_size = esp_qrcode_get_size(qrcode);
    if (qr_size <= 0) {
        lcd_fill_rect(box_x, box_y, box_sz, box_sz, COLOR_WHITE);
        return;
    }

    int scale = 156 / qr_size;
    if (scale < 1) {
        scale = 1;
    }

    const int qr_px = qr_size * scale;
    const int pad_x = (box_sz - qr_px) / 2;
    const int pad_y = (box_sz - qr_px) / 2;

    const uint16_t be_white = RGB565_BE(COLOR_WHITE);
    const uint16_t be_black = RGB565_BE(COLOR_BLACK);
    const int max_rows = (int)(LCD_DRAW_BUF_PIXELS / box_sz);

    int cur_y = 0;
    while (cur_y < box_sz) {
        int chunk_h = box_sz - cur_y;
        if (chunk_h > max_rows) {
            chunk_h = max_rows;
        }

        lcd_wait_dma();
        for (int r = 0; r < chunk_h; r++) {
            int ly = cur_y + r;
            uint16_t *dst = &s_draw_buf[r * box_sz];

            if (ly < pad_y || ly >= (pad_y + qr_px)) {
                for (int lx = 0; lx < box_sz; lx++) {
                    dst[lx] = be_white;
                }
            } else {
                int qy = (ly - pad_y) / scale;
                for (int lx = 0; lx < box_sz; lx++) {
                    if (lx >= pad_x && lx < (pad_x + qr_px)) {
                        int qx = (lx - pad_x) / scale;
                        dst[lx] = esp_qrcode_get_module(qrcode, qx, qy) ? be_black : be_white;
                    } else {
                        dst[lx] = be_white;
                    }
                }
            }
        }
        lcd_flush_rect(box_x, box_y + cur_y, box_x + box_sz, box_y + cur_y + chunk_h);
        cur_y += chunk_h;
    }
}

void display_st7789_show_qr(const char *service_name, const char *pop)
{
    if (s_panel_handle == NULL || service_name == NULL || pop == NULL) {
        return;
    }

    if ((s_screen_mode == LCD_MODE_QR) &&
        (strncmp(s_last_qr_name, service_name, sizeof(s_last_qr_name)) == 0) &&
        (strncmp(s_last_qr_pop, pop, sizeof(s_last_qr_pop)) == 0)) {
        return;
    }

    s_screen_mode = LCD_MODE_QR;
    s_has_rendered_monitor = false;
    snprintf(s_last_qr_name, sizeof(s_last_qr_name), "%s", service_name);
    snprintf(s_last_qr_pop, sizeof(s_last_qr_pop), "%s", pop);

    lcd_fill_rect(0, 0, LCD_H_RES, LCD_V_RES, COLOR_BG_DARK);
    lcd_draw_text_box(12, 4, 216, 16, "SCAN RAINMAKER QR", 2, COLOR_CYAN, COLOR_BG_DARK, true);

    char payload[128];
    snprintf(payload, sizeof(payload),
             "{\"ver\":\"v1\",\"name\":\"%s\",\"pop\":\"%s\",\"transport\":\"ble\"}",
             service_name, pop);

    esp_qrcode_config_t qr_cfg = ESP_QRCODE_CONFIG_DEFAULT();
    qr_cfg.display_func = lcd_qr_render_cb;
    qr_cfg.max_qrcode_version = 10;
    qr_cfg.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;

    if (esp_qrcode_generate(&qr_cfg, payload) != ESP_OK) {
        lcd_fill_rect(32, 24, 176, 176, COLOR_WHITE);
        lcd_draw_text_box(40, 96, 160, 24, "QR ERROR", 2, COLOR_DANGER_RED, COLOR_WHITE, true);
    }

    char ble_line[32];
    char pop_line[28];
    snprintf(ble_line, sizeof(ble_line), "BLE: %s", service_name);
    snprintf(pop_line, sizeof(pop_line), "PoP: %s", pop);

    lcd_draw_text_box(10, 204, 220, 15, ble_line, 2, COLOR_CYAN,       COLOR_BG_DARK, true);
    lcd_draw_text_box(10, 221, 220, 15, pop_line, 2, COLOR_WARN_AMBER, COLOR_BG_DARK, true);
}

void display_st7789_show_wifi_reset(void)
{
    if (s_panel_handle == NULL || s_screen_mode == LCD_MODE_WIFI_RESET) {
        return;
    }

    s_screen_mode = LCD_MODE_WIFI_RESET;
    s_has_rendered_monitor = false;

    lcd_fill_rect(0, 0, LCD_H_RES, LCD_V_RES, COLOR_BG_DARK);
    lcd_draw_rect_border(2, 2, 236, 236, 5, COLOR_WARN_AMBER);
    lcd_draw_text_box(20, 72,  200, 28, "WIFI RESET",   3, COLOR_WARN_AMBER, COLOR_BG_DARK, true);
    lcd_fill_rect(30, 114, 180, 2, COLOR_DANGER_RED);
    lcd_draw_text_box(20, 132, 200, 24, "REBOOTING...", 2, COLOR_WHITE,      COLOR_BG_DARK, true);
}

void display_st7789_update(const TrangThaiHeThong_t *state)
{
    if (state == NULL || s_panel_handle == NULL) {
        return;
    }

    bool force_all = (!s_has_rendered_monitor) || (s_screen_mode != LCD_MODE_MONITOR);
    s_screen_mode = LCD_MODE_MONITOR;

    if (force_all) {
        lcd_draw_monitor_static();
    }

    bool level_changed = force_all || (state->muc_canh_bao != s_last_state.muc_canh_bao);
    if (level_changed) {
        uint16_t banner_bg = COLOR_SAFE_GREEN;
        uint16_t banner_fg = COLOR_WHITE;
        const char *banner_txt = "SAFE";

        if (state->muc_canh_bao == MUC_CANH_BAO) {
            banner_bg = COLOR_WARN_AMBER;
            banner_fg = COLOR_BLACK;
            banner_txt = "WARNING";
        } else if (state->muc_canh_bao == MUC_NGUY_HIEM) {
            banner_bg = COLOR_DANGER_BANNER;
            banner_fg = COLOR_WHITE;
            banner_txt = "DANGER!";
        }

        lcd_fill_rect(0, 0, LCD_H_RES, 55, banner_bg);
        lcd_draw_text_box(20, 14, 200, 27, banner_txt, 3, banner_fg, banner_bg, true);
    }

    if (force_all || (state->co_lua != s_last_state.co_lua)) {
        if (state->co_lua) {
            lcd_draw_text_box(110, 66, 118, 26, "FIRE!", 2, COLOR_WHITE, COLOR_DANGER_RED, true);
        } else {
            lcd_draw_text_box(110, 66, 118, 26, "SAFE",  2, COLOR_SAFE_TEXT, COLOR_PANEL_DARK, true);
        }
    }

    bool thr_changed = force_all || (fabsf(state->nguong_khi_bao - s_last_state.nguong_khi_bao) >= 0.05f);
    bool gas_changed = thr_changed || (state->co_khi != s_last_state.co_khi) ||
                       (fabsf(state->ppm - s_last_state.ppm) >= 0.05f);

    if (gas_changed) {
        char gas_buf[20];
        if (state->ppm >= 1000.0f) {
            snprintf(gas_buf, sizeof(gas_buf), "%.0f ppm", state->ppm);
        } else {
            snprintf(gas_buf, sizeof(gas_buf), "%.1f ppm", state->ppm);
        }

        float safe_thr = (state->nguong_khi_bao > 0.1f) ? state->nguong_khi_bao : 5.0f;
        uint16_t gas_col = COLOR_WHITE;
        if (state->co_khi || state->ppm >= safe_thr) {
            gas_col = COLOR_DANGER_RED;
        } else if (state->ppm >= (0.7f * safe_thr)) {
            gas_col = COLOR_WARN_AMBER;
        }

        lcd_draw_text_box(68, 106, 160, 22, gas_buf, 2, gas_col, COLOR_BG_DARK, false);
        lcd_draw_gas_bar(12, 134, 216, 14, state->ppm, state->nguong_khi_bao, state->co_khi);
    }

    if (thr_changed) {
        char thr_buf[24];
        snprintf(thr_buf, sizeof(thr_buf), "THR: %.1f ppm", state->nguong_khi_bao);
        lcd_draw_text_box(12, 162, 216, 18, thr_buf, 2, COLOR_CYAN, COLOR_BG_DARK, false);
    }

    if (force_all || (state->so_lan_su_co != s_last_state.so_lan_su_co)) {
        char evt_buf[24];
        snprintf(evt_buf, sizeof(evt_buf), "EVENTS: %lu", (unsigned long)state->so_lan_su_co);
        lcd_draw_text_box(12, 183, 216, 18, evt_buf, 2, COLOR_WHITE, COLOR_BG_DARK, false);
    }

    if (force_all || (state->cloud_online != s_last_state.cloud_online)) {
        if (state->cloud_online) {
            lcd_draw_text_box(10, 214, 102, 20, "NET: ON",  2, COLOR_CYAN,       COLOR_PANEL_DARK, false);
        } else {
            lcd_draw_text_box(10, 214, 102, 20, "NET: OFF", 2, COLOR_MUTED_TEXT, COLOR_PANEL_DARK, false);
        }
    }

    s_last_state = *state;
    s_has_rendered_monitor = true;
}
