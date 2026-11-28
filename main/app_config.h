#ifndef APP_CONFIG_H
#define APP_CONFIG_H

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_lcd_types.h"

/* ========================================================================= *
 * 1. SO DO CHAN PHAN CUNG (ESP32-C3)
 *    Tranh UART0 (GPIO20/21) va USB-JTAG (GPIO18/19)
 * ========================================================================= */

/* Cam bien lua (Digital, Active-Low: 0 = co lua) */
#define PIN_FLAME_SENSOR        GPIO_NUM_2
#define FLAME_ACTIVE_LEVEL      0

/* Coi bao dong Buzzer (Active-High: 1 = keu) */
#define PIN_BUZZER              GPIO_NUM_3

/* Dai LED RGB WS2812 (RMT) */
#define PIN_LED_STRIP           GPIO_NUM_5
#define SO_BONG_LED             8

/* Nut nhan Mute tat coi tam thoi (nut BOOT ESP32-C3, keo len noi, Active-Low) */
#define PIN_MUTE_BTN            GPIO_NUM_9
#define MUTE_BTN_ACTIVE_LEVEL   0

/* Cam bien khi MQ-9 tren ADC_UNIT_1 */
#define ADC_UNIT_SENSORS        ADC_UNIT_1
#define ADC_CH_MQ9              ADC_CHANNEL_0   /* GPIO0 tren ESP32-C3 */
#define ADC_BITWIDTH_SENSORS    ADC_BITWIDTH_12

/* Man hinh tron RGB GC9A01 (240x240, SPI) */
#define LCD_SPI_HOST            SPI2_HOST
#define LCD_H_RES               240
#define LCD_V_RES               240
#define LCD_PIXEL_CLOCK_HZ      (20 * 1000 * 1000)

#define PIN_LCD_SCLK            GPIO_NUM_4
#define PIN_LCD_MOSI            GPIO_NUM_6
#define PIN_LCD_CS              GPIO_NUM_7
#define PIN_LCD_DC              GPIO_NUM_8
#define PIN_LCD_RST             GPIO_NUM_10
#define PIN_LCD_BL              (-1)            /* Noi 3.3V truc tiep hoac doi sang GPIO */

/* Cau hinh mau GC9A01 (chinh neu module phan cung dao RGB/BGR hoac INVON) */
#define LCD_RGB_ORDER           LCD_RGB_ELEMENT_ORDER_BGR
#define LCD_INVERT_COLORS       1

/* ========================================================================= *
 * 2. THONG SO CAM BIEN & NGUONG HYSTERESIS
 * ========================================================================= */

/* MQ-9 Gas/CO */
#define MQ9_ADC_ATTEN           ADC_ATTEN_DB_12
#define V_REF                   3.3f
#define ADC_LEVEL               4095.0f         /* 2^12 - 1 */
#define MQ_RO                   1.0f            /* Ro trong khong khi sach (kOhm) */
#define KHI_NGUONG_BAO          5.0f            /* >= nguong nay bat canh bao (ppm) */
#define KHI_NGUONG_TAT          4.0f            /* <= nguong nay tat canh bao (ppm) */

/* ========================================================================= *
 * 3. CHU KY THOI GIAN & THAM SO FREERTOS
 * ========================================================================= */

#define PREHEAT_TIME_MS             3000        /* Thoi gian lam nong MQ-9 khi khoi dong */
#define FLAME_DEBOUNCE_MS           10          /* Loc nhieu ngan giu phan hoi tia lua nhanh */
#define MQ9_READ_PERIOD_MS          1000        /* Chu ky doc MQ-9 */
#define LCD_REFRESH_PERIOD_MS       300         /* Chu ky lam tuoi dinh ky GC9A01 */

#define ALARM_HOLD_TIME_MS          3000        /* Giu canh bao lua & khi toi thieu 3 giay */
#define EFFECT_PERIOD_WARNING_MS    500         /* Chu ky nhay Vang muc WARNING */
#define EFFECT_PERIOD_DANGER_MS     200         /* Chu ky nhay Do muc DANGER */
#define MUTE_DEBOUNCE_MS            50          /* Chong doi nut Mute */
#define MUTE_TIMEOUT_MS             15000       /* Tu dong bat lai coi sau 15 giay */
#define BOOT_RESET_HOLD_MS          5000        /* Giu nut BOOT >= 5s de reset Wi-Fi */
#define BOOT_RESET_POLL_MS          50          /* Chu ky kiem tra giu nut BOOT */
#define QR_DISPLAY_TIMEOUT_MS       90000       /* Tu dong an QR ve giao dien Local sau 90s */

#define SENSOR_QUEUE_LEN            8
#define LOG_SEM_MAX_COUNT           10
#define LOG_RING_BUFFER_SIZE        10

/* Stack size (toi thieu 3072 - 6144 bytes/task) */
#define TASK_STACK_FLAME            3072
#define TASK_STACK_CENTER           4096
#define TASK_STACK_MQ9              3072
#define TASK_STACK_MUTE             3072
#define TASK_STACK_LCD              6144
#define TASK_STACK_LOG              3072
#define TASK_STACK_RMAKER           6144

/* Do uu tien cac Task */
#define TASK_PRIO_FLAME             5
#define TASK_PRIO_CENTER            4
#define TASK_PRIO_MQ9               3
#define TASK_PRIO_MUTE              3
#define TASK_PRIO_LCD               2
#define TASK_PRIO_LOG               1
#define TASK_PRIO_RMAKER            1

/* ========================================================================= *
 * 4. CAU HINH ESP RAINMAKER & BLE PROVISIONING
 * ========================================================================= */

#define RMAKER_NODE_NAME            "Fire & Gas Alarm"
#define RMAKER_NODE_TYPE            "Safety Sensor"
#define RMAKER_DEVICE_NAME          "Fire & Gas Detector"

#define RMAKER_USE_FIXED_POP        0           /* 1: dung RMAKER_POP_FIXED, 0: sinh tu MAC */
#define RMAKER_POP_FIXED            "12345678"

#define RMAKER_ALERT_COOLDOWN_MS    20000       /* Chong spam Push Alert cung muc do */
#define RMAKER_REPORT_PERIOD_MS     5000        /* Chu ky bao cao dinh ky len Cloud */
#define RMAKER_PPM_REPORT_DELTA     0.5f        /* Gui ngay khi PPM bien thien >= 0.5 */

#define RMAKER_GAS_THRESHOLD_MIN    2.0f
#define RMAKER_GAS_THRESHOLD_MAX    20.0f
#define RMAKER_GAS_THRESHOLD_STEP   0.5f
#define RMAKER_GAS_THRESHOLD_DEF    KHI_NGUONG_BAO

#endif /* APP_CONFIG_H */
