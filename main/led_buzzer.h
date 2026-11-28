#ifndef LED_BUZZER_H
#define LED_BUZZER_H

#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    LED_COLOR_OFF = 0,
    LED_COLOR_GREEN,
    LED_COLOR_YELLOW,
    LED_COLOR_RED,
    LED_COLOR_BLUE_BOOT
} LedColorMode_t;

/**
 * @brief Khoi tao GPIO Buzzer va dai LED WS2812 (RMT).
 */
esp_err_t led_buzzer_init(void);

/**
 * @brief Bat hoac tat coi Buzzer (Active-High).
 */
void DieuKhienBuzzer(bool is_on);

/**
 * @brief Cap nhat mau dai LED RGB WS2812.
 */
void led_buzzer_set_led(LedColorMode_t color);

#endif /* LED_BUZZER_H */
