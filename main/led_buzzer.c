#include "led_buzzer.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "led_strip.h"
#include "app_config.h"

static const char *TAG = "LED_BUZZER";

static led_strip_handle_t s_led_strip = NULL;
static LedColorMode_t s_last_color = (LedColorMode_t)(-1);

esp_err_t led_buzzer_init(void)
{
    gpio_config_t buz_cfg = {
        .pin_bit_mask = (1ULL << PIN_BUZZER),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&buz_cfg), TAG, "config buzzer GPIO failed");
    gpio_set_level(PIN_BUZZER, 0);

    led_strip_config_t strip_config = {
        .strip_gpio_num = PIN_LED_STRIP,
        .max_leds = SO_BONG_LED,
    };
    led_strip_rmt_config_t rmt_config = {
        .resolution_hz = 10 * 1000 * 1000,
        .flags.with_dma = false,
    };
    ESP_RETURN_ON_ERROR(led_strip_new_rmt_device(&strip_config, &rmt_config, &s_led_strip),
                        TAG, "init led_strip RMT failed");

    led_strip_clear(s_led_strip);
    s_last_color = LED_COLOR_OFF;
    return ESP_OK;
}

void DieuKhienBuzzer(bool is_on)
{
    gpio_set_level(PIN_BUZZER, is_on ? 1 : 0);
}

void led_buzzer_set_led(LedColorMode_t color)
{
    if (s_led_strip == NULL || color == s_last_color) {
        return;
    }

    if (color == LED_COLOR_OFF) {
        led_strip_clear(s_led_strip);
        s_last_color = color;
        return;
    }

    uint8_t r = 0, g = 0, b = 0;
    switch (color) {
        case LED_COLOR_GREEN:
            g = 50;
            break;
        case LED_COLOR_YELLOW:
            r = 180;
            g = 110;
            break;
        case LED_COLOR_RED:
            r = 255;
            break;
        case LED_COLOR_BLUE_BOOT:
            g = 15;
            b = 50;
            break;
        default:
            break;
    }

    for (int i = 0; i < SO_BONG_LED; i++) {
        led_strip_set_pixel(s_led_strip, i, r, g, b);
    }
    led_strip_refresh(s_led_strip);
    s_last_color = color;
}
