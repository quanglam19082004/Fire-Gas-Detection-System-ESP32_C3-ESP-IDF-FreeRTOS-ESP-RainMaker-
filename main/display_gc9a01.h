#ifndef DISPLAY_GC9A01_H
#define DISPLAY_GC9A01_H

#include <stdint.h>
#include "esp_err.h"
#include "app_types.h"

/**
 * @brief Khoi tao bus SPI2 va man hinh tron RGB GC9A01 (240x240).
 */
esp_err_t display_gc9a01_init(void);

/**
 * @brief Hien thi man hinh khoi dong / pre-heat MQ-9 trong vung an toan hinh tron.
 */
void display_gc9a01_show_boot(uint32_t preheat_ms);

/**
 * @brief Ve khung giao dien giam sat tinh sau khi hoan tat dong bo khoi dong.
 */
void display_gc9a01_render_monitor_frame(void);

/**
 * @brief Cap nhat cac vung thong tin thay doi tren man hinh GC9A01 (chong chop).
 */
void display_gc9a01_update(const TrangThaiHeThong_t *state);

/**
 * @brief Hien thi ma QR + PoP BLE Provisioning cho ESP RainMaker tren GC9A01.
 */
void display_gc9a01_show_qr(const char *service_name, const char *pop);

/**
 * @brief Hien thi thong bao dang reset cau hinh Wi-Fi khi giu nut BOOT >= 5s.
 */
void display_gc9a01_show_wifi_reset(void);

#endif /* DISPLAY_GC9A01_H */
