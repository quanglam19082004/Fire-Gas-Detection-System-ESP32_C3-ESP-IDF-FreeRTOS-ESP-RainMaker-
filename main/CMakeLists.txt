idf_component_register(
    SRCS
        "main.c"
        "sensor_adc.c"
        "display_st7789.c"
        "led_buzzer.c"
        "rainmaker_app.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_driver_gpio
        esp_driver_spi
        esp_adc
        esp_lcd
        nvs_flash
        esp_wifi
        esp_netif
        esp_event
)
