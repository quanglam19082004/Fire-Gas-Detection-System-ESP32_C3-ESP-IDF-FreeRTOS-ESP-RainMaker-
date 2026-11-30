#ifndef DISPLAY_ST7789_H
#define DISPLAY_ST7789_H

#include <stdint.h>
#include "esp_err.h"
#include "app_types.h"

/**
 * @brief Initialize SPI2 bus, DMA strip buffer, and 1.54" TFT ST7789 (240x240).
 */
esp_err_t display_st7789_init(void);

/**
 * @brief Render the full-square boot / MQ-9 pre-heat screen.
 */
void display_st7789_show_boot(uint32_t preheat_ms);

/**
 * @brief Reset cached monitor state so the next update paints the full monitor layout.
 */
void display_st7789_render_monitor_frame(void);

/**
 * @brief Incrementally update changed regions on the 240x240 monitor screen.
 */
void display_st7789_update(const TrangThaiHeThong_t *state);

/**
 * @brief Render BLE Provisioning QR code (176x176 quiet zone) and PoP on ST7789.
 */
void display_st7789_show_qr(const char *service_name, const char *pop);

/**
 * @brief Render the Wi-Fi reset confirmation screen before rebooting.
 */
void display_st7789_show_wifi_reset(void);

#endif /* DISPLAY_ST7789_H */
