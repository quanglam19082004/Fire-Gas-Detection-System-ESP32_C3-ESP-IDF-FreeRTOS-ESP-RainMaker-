idf_component_register(
    SRCS
        "main.c"
        "sensor_adc.c"
        "display_gc9a01.c"
        "led_buzzer.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_driver_gpio
        esp_driver_spi
        esp_adc
        esp_lcd
)
