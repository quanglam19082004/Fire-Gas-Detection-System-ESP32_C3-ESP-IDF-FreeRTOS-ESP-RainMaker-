#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include "freertos/timers.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_err.h"

#include "app_config.h"
#include "app_types.h"
#include "sensor_adc.h"
#include "led_buzzer.h"
#include "display_st7789.h"
#include "rainmaker_app.h"

static const char *TAG = "FIRE_ALARM_SYS";

/* ========================================================================= *
 * TAI NGUYEN FREERTOS (7 CO CHE: 6 TASKS, QUEUE, TIMERS, SEM, MUTEX, EG, NOTIFY)
 * ========================================================================= */
static TaskHandle_t xTaskLuaHandle = NULL;
static QueueHandle_t xSensorQueue = NULL;
static SemaphoreHandle_t xStateMutex = NULL;
static SemaphoreHandle_t xBtnSem = NULL;
static SemaphoreHandle_t xAlertSem = NULL;
static EventGroupHandle_t xBootSyncGroup = NULL;
static EventGroupHandle_t xAlarmEventGroup = NULL;

static TimerHandle_t xTimerGiuLua = NULL;
static TimerHandle_t xTimerGiuKhi = NULL;
static TimerHandle_t xTimerHieuUng = NULL;
static TimerHandle_t xTimerDebounceBtn = NULL;
static TimerHandle_t xTimerQrTimeout = NULL;

/* ========================================================================= *
 * DU LIEU CHIA SE (BAO VE BOI xStateMutex)
 * ========================================================================= */
static TrangThaiHeThong_t s_system_state = {0};
static volatile bool s_manual_beep_active = false;

void app_reset_event_count(void)
{
    if (xStateMutex != NULL && xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
        s_system_state.so_lan_su_co = 0;
        xSemaphoreGive(xStateMutex);
    }
    if (xAlarmEventGroup != NULL) {
        xEventGroupSetBits(xAlarmEventGroup, BIT_UI_UPDATE | BIT_CLOUD_SYNC);
    }
    ESP_LOGI(TAG, "Event counter (EVENTS / Incident Count) reset to 0");
}

/* ========================================================================= *
 * TRINH PHUC VU NGAT (ISR) - TUYET DOI KHONG BLOCK HAY GOI LOG/SPI/RMT
 * ========================================================================= */
static void flame_gpio_isr_handler(void *arg)
{
    (void)arg;
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    if (xTaskLuaHandle != NULL) {
        vTaskNotifyGiveFromISR(xTaskLuaHandle, &xHigherPriorityTaskWoken);
        portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    }
}

static void btn_gpio_isr_handler(void *arg)
{
    (void)arg;
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    if (xTimerDebounceBtn != NULL) {
        xTimerResetFromISR(xTimerDebounceBtn, &xHigherPriorityTaskWoken);
        portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    }
}

/* ========================================================================= *
 * SOFTWARE TIMER CALLBACKS - CHAY TRONG Tmr Svc, KHONG BLOCK/LOG/SPI/RMT
 * ========================================================================= */
static void prvTimerGiuLuaCallback(TimerHandle_t xTimer)
{
    (void)xTimer;
    EventBits_t bits = xEventGroupGetBits(xAlarmEventGroup);
    if ((bits & BIT_LUA) == 0U) {
        xEventGroupClearBits(xAlarmEventGroup, BIT_GIU_LUA);
        xEventGroupSetBits(xAlarmEventGroup, BIT_CENTER_EVAL | BIT_UI_UPDATE);
    }
}

static void prvTimerGiuKhiCallback(TimerHandle_t xTimer)
{
    (void)xTimer;
    EventBits_t bits = xEventGroupGetBits(xAlarmEventGroup);
    if ((bits & BIT_KHI) == 0U) {
        xEventGroupClearBits(xAlarmEventGroup, BIT_GIU_KHI);
        xEventGroupSetBits(xAlarmEventGroup, BIT_CENTER_EVAL | BIT_UI_UPDATE);
    }
}

static void prvTimerHieuUngCallback(TimerHandle_t xTimer)
{
    (void)xTimer;
    xEventGroupSetBits(xAlarmEventGroup, BIT_LED_TICK);
}

static void prvTimerDebounceBtnCallback(TimerHandle_t xTimer)
{
    (void)xTimer;
    if (gpio_get_level(PIN_USER_BTN) == USER_BTN_ACTIVE_LEVEL) {
        (void)xSemaphoreGive(xBtnSem);
    }
}

static void prvTimerQrTimeoutCallback(TimerHandle_t xTimer)
{
    (void)xTimer;
    xEventGroupSetBits(xAlarmEventGroup, BIT_QR_TIMEOUT | BIT_UI_UPDATE);
}

/* ========================================================================= *
 * TASK 1 (Priority 5): XU LY CAM BIEN LUA QUA TASK NOTIFICATION
 * ========================================================================= */
static void vTaskXuLyLua(void *pvParameters)
{
    (void)pvParameters;

    /* Cho dong bo khoi dong voi man hinh GC9A01 va MQ-9 pre-heat */
    xEventGroupSync(xBootSyncGroup, BOOT_BIT_FLAME, BOOT_BITS_ALL, portMAX_DELAY);
    xEventGroupSetBits(xAlarmEventGroup, BIT_BOOT_DONE);

    /* Kich hoat ngat canh ca 2 suon sau khi ket thuc khoi dong */
    gpio_set_intr_type(PIN_FLAME_SENSOR, GPIO_INTR_ANYEDGE);
    gpio_intr_enable(PIN_FLAME_SENSOR);

    bool last_flame = (gpio_get_level(PIN_FLAME_SENSOR) == FLAME_ACTIVE_LEVEL);
    if (last_flame) {
        xTimerReset(xTimerGiuLua, 0);
        xEventGroupSetBits(xAlarmEventGroup, BIT_LUA | BIT_GIU_LUA | BIT_CENTER_EVAL);
        ESP_LOGW(TAG, "Flame sensor: FIRE detected on boot!");
    }

    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        /* Doc ngay muc GPIO de bat kip tia lua loe nhanh */
        if (gpio_get_level(PIN_FLAME_SENSOR) == FLAME_ACTIVE_LEVEL) {
            xTimerReset(xTimerGiuLua, 0);
            xEventGroupSetBits(xAlarmEventGroup, BIT_LUA | BIT_GIU_LUA | BIT_CENTER_EVAL);
            if (!last_flame) {
                last_flame = true;
                ESP_LOGW(TAG, "Flame sensor: FIRE DETECTED (hold %d ms)!", ALARM_HOLD_TIME_MS);
            }
            vTaskDelay(pdMS_TO_TICKS(FLAME_DEBOUNCE_MS));
        } else {
            /* Loc nhieu ngan truoc khi xoa BIT_LUA tuc thoi; TUYET DOI khong xoa BIT_GIU_LUA */
            vTaskDelay(pdMS_TO_TICKS(FLAME_DEBOUNCE_MS));
            if (gpio_get_level(PIN_FLAME_SENSOR) == FLAME_ACTIVE_LEVEL) {
                xTimerReset(xTimerGiuLua, 0);
                xEventGroupSetBits(xAlarmEventGroup, BIT_LUA | BIT_GIU_LUA | BIT_CENTER_EVAL);
                last_flame = true;
            } else if (last_flame) {
                last_flame = false;
                xTimerReset(xTimerGiuLua, 0);
                xEventGroupClearBits(xAlarmEventGroup, BIT_LUA);
                xEventGroupSetBits(xAlarmEventGroup, BIT_CENTER_EVAL);
                ESP_LOGI(TAG, "Flame sensor: Flame cleared (holding alarm %d ms)", ALARM_HOLD_TIME_MS);
            }
        }
    }
}

/* ========================================================================= *
 * TASK 2 (Priority 3): DOC CAM BIEN KHI MQ-9 (HYSTERESIS + QUEUE)
 * ========================================================================= */
static void vTaskDocCamBienKhi(void *pvParameters)
{
    (void)pvParameters;

    ESP_LOGI(TAG, "Pre-heating MQ-9 gas sensor (%d ms)...", PREHEAT_TIME_MS);
    vTaskDelay(pdMS_TO_TICKS(PREHEAT_TIME_MS));

    xEventGroupSync(xBootSyncGroup, BOOT_BIT_MQ9, BOOT_BITS_ALL, portMAX_DELAY);
    xEventGroupSetBits(xAlarmEventGroup, BIT_BOOT_DONE);

    bool co_nguy_hiem = false;
    ThongTinCamBien_t msg = { .eNguon = eCamBienMQ9 };
    TickType_t xLastWakeTime = xTaskGetTickCount();

    for (;;) {
        float ppm = 0.0f;
        int raw = 0;

        float nguong_bao = KHI_NGUONG_BAO;
        float nguong_tat = KHI_NGUONG_TAT;
        if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
            nguong_bao = s_system_state.nguong_khi_bao;
            nguong_tat = s_system_state.nguong_khi_tat;
            xSemaphoreGive(xStateMutex);
        }

        if (sensor_adc_read_mq9(&ppm, &raw) == ESP_OK) {
            if (ppm >= nguong_bao) {
                co_nguy_hiem = true;
            } else if (ppm <= nguong_tat) {
                co_nguy_hiem = false;
            }

            msg.fGiaTri = ppm;
            msg.bNguyHiem = co_nguy_hiem;

            if (xQueueSend(xSensorQueue, &msg, pdMS_TO_TICKS(20)) == pdPASS) {
                xEventGroupSetBits(xAlarmEventGroup, BIT_CENTER_EVAL);
            } else {
                ESP_LOGW(TAG, "xSensorQueue full when sending MQ-9 data");
            }
        }

        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(MQ9_READ_PERIOD_MS));
    }
}

/* ========================================================================= *
 * TASK 3 (Priority 3): XU LY NUT NHAN (1 NHAN: RESET EVENTS | 2 NHAN: RESET WIFI)
 * ========================================================================= */
static void vTaskXuLyNutNhan(void *pvParameters)
{
    (void)pvParameters;

    xEventGroupWaitBits(xAlarmEventGroup, BIT_BOOT_DONE, pdFALSE, pdTRUE, portMAX_DELAY);
    gpio_set_intr_type(PIN_USER_BTN, GPIO_INTR_NEGEDGE);
    gpio_intr_enable(PIN_USER_BTN);

    for (;;) {
        if (xSemaphoreTake(xBtnSem, portMAX_DELAY) == pdTRUE) {
            if (xSemaphoreTake(xBtnSem, pdMS_TO_TICKS(BTN_DOUBLE_CLICK_MS)) == pdTRUE) {
                /* NHAN 2 LAN LIEN TIEP -> RESET WIFI */
                gpio_intr_disable(PIN_USER_BTN);
                while (xSemaphoreTake(xBtnSem, 0) == pdTRUE) {
                    /* Xoa su kien du tranh nhan thua lan 3 */
                }

                ESP_LOGW(TAG, "User button double-pressed -> Resetting Wi-Fi & rebooting!");

                if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
                    s_system_state.wifi_resetting = true;
                    s_system_state.qr_display_active = false;
                    xSemaphoreGive(xStateMutex);
                }
                if (xTimerQrTimeout != NULL) {
                    xTimerStop(xTimerQrTimeout, 0);
                }
                xEventGroupSetBits(xAlarmEventGroup, BIT_WIFI_RESETTING | BIT_UI_UPDATE);

                /* Cho LCD ve thong bao va keu 2 tieng bip ngan xac nhan */
                vTaskDelay(pdMS_TO_TICKS(80));
                s_manual_beep_active = true;
                DieuKhienBuzzer(true);
                vTaskDelay(pdMS_TO_TICKS(100));
                DieuKhienBuzzer(false);
                vTaskDelay(pdMS_TO_TICKS(80));
                DieuKhienBuzzer(true);
                vTaskDelay(pdMS_TO_TICKS(100));
                DieuKhienBuzzer(false);
                s_manual_beep_active = false;

                rainmaker_app_trigger_wifi_reset();

                /* Cho reboot trong 2s, khong nhan lai cho den khi xong */
                vTaskDelay(pdMS_TO_TICKS(3000));
                gpio_intr_enable(PIN_USER_BTN);
            } else {
                /* NHAN 1 LAN -> RESET BIEN DEM SU KIEN (EVENTS) VE 0 */
                ESP_LOGI(TAG, "User button single-pressed -> Resetting EVENTS counter to 0");
                app_reset_event_count();

                MucCanhBao_t level = MUC_AN_TOAN;
                if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
                    level = s_system_state.muc_canh_bao;
                    xSemaphoreGive(xStateMutex);
                }
                if (level == MUC_AN_TOAN) {
                    s_manual_beep_active = true;
                    DieuKhienBuzzer(true);
                    vTaskDelay(pdMS_TO_TICKS(80));
                    DieuKhienBuzzer(false);
                    s_manual_beep_active = false;
                }
            }
        }
    }
}

/* ========================================================================= *
 * TASK 4 (Priority 4): XU LY TRUNG TAM, PHAN CAP CANH BAO & DIEU KHIEN
 * ========================================================================= */
static void vTaskXuLyTrungTam(void *pvParameters)
{
    (void)pvParameters;

    xEventGroupWaitBits(xAlarmEventGroup, BIT_BOOT_DONE, pdFALSE, pdTRUE, portMAX_DELAY);

    led_buzzer_set_led(LED_COLOR_GREEN);
    DieuKhienBuzzer(false);
    xEventGroupSetBits(xAlarmEventGroup, BIT_UI_UPDATE);
    ESP_LOGI(TAG, "System entering monitoring mode (MQ-9 + Flame sensor)!");

    float cur_ppm = 0.0f;
    float prev_sync_ppm = 0.0f;
    bool prev_co_lua = false;
    bool prev_co_khi = false;
    bool blink_on = false;
    MucCanhBao_t prev_level = MUC_AN_TOAN;

    for (;;) {
        EventBits_t wake_bits = xEventGroupWaitBits(
            xAlarmEventGroup,
            BIT_CENTER_EVAL | BIT_LED_TICK,
            pdTRUE,
            pdFALSE,
            portMAX_DELAY
        );

        /* 1. Rut sach cac mau cam bien MQ-9 tu xSensorQueue */
        ThongTinCamBien_t msg;
        bool sensor_updated = false;
        while (xQueueReceive(xSensorQueue, &msg, 0) == pdPASS) {
            if (msg.eNguon == eCamBienMQ9) {
                cur_ppm = msg.fGiaTri;
                if (msg.bNguyHiem) {
                    xEventGroupSetBits(xAlarmEventGroup, BIT_KHI | BIT_GIU_KHI);
                    xTimerReset(xTimerGiuKhi, 0);
                } else {
                    xEventGroupClearBits(xAlarmEventGroup, BIT_KHI);
                }
                sensor_updated = true;
            }
        }

        /* 2. Doc cac bit tuc thoi va bit giu 3 giay */
        EventBits_t bits = xEventGroupGetBits(xAlarmEventGroup);
        bool co_lua_tuc_thoi = (bits & BIT_LUA) != 0U;
        bool co_khi_tuc_thoi = (bits & BIT_KHI) != 0U;
        bool nho_lua = (bits & BIT_GIU_LUA) != 0U;
        bool nho_khi = (bits & BIT_GIU_KHI) != 0U;

        /* Lam tuoi timer giu neu cam bien van dang kich hoat lien tuc */
        if ((wake_bits & BIT_CENTER_EVAL) != 0U) {
            if (co_lua_tuc_thoi) {
                xEventGroupSetBits(xAlarmEventGroup, BIT_GIU_LUA);
                xTimerReset(xTimerGiuLua, 0);
                nho_lua = true;
            }
            if (co_khi_tuc_thoi) {
                xEventGroupSetBits(xAlarmEventGroup, BIT_GIU_KHI);
                xTimerReset(xTimerGiuKhi, 0);
                nho_khi = true;
            }
        }

        /* 3. Ket hop trang thai tuc thoi va co nho 3 giay */
        bool co_lua = (co_lua_tuc_thoi || nho_lua);
        bool co_khi = (co_khi_tuc_thoi || nho_khi);

        /* Phan cap 3 muc ket hop OR va AND cho 2 cam bien (Lua + MQ-9) */
        MucCanhBao_t effective_level = MUC_AN_TOAN;
        if (co_lua && co_khi) {
            effective_level = MUC_NGUY_HIEM;   /* Lua && Khi doc -> DANGER */
        } else if (co_lua) {
            effective_level = MUC_NGUY_HIEM;   /* Chi co lua -> DANGER */
        } else if (co_khi) {
            effective_level = MUC_CANH_BAO;    /* Chi co khi doc -> WARNING */
        }

        /* 4. Phat hien su co moi (SAFE -> WARNING/DANGER) hoac leo thang (WARNING -> DANGER) */
        bool enter_warning = (effective_level == MUC_CANH_BAO && prev_level == MUC_AN_TOAN);
        bool enter_danger = (effective_level == MUC_NGUY_HIEM && prev_level != MUC_NGUY_HIEM);
        bool new_incident = (enter_warning || enter_danger);

        /* 5. Cap nhat trang thai dung chung & so_lan_su_co duoi xStateMutex */
        if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
            s_system_state.ppm = cur_ppm;
            s_system_state.co_lua = co_lua;
            s_system_state.co_khi = co_khi;
            s_system_state.muc_canh_bao = effective_level;

            if (new_incident) {
                s_system_state.so_lan_su_co++;
            }
            xSemaphoreGive(xStateMutex);
        }

        /* Day su co moi vao Counting Semaphore xAlertSem cho vTaskRainMaker */
        if (new_incident) {
            (void)xSemaphoreGive(xAlertSem);
        }

        /* 6. Dieu khien hieu ung LED Strip & Buzzer truc tiep (khong qua Mute) */
        if (effective_level != prev_level) {
            if (effective_level == MUC_AN_TOAN) {
                if (xTimerIsTimerActive(xTimerHieuUng) != pdFALSE) {
                    xTimerStop(xTimerHieuUng, 0);
                }
                blink_on = false;
                led_buzzer_set_led(LED_COLOR_GREEN);
                if (!s_manual_beep_active && ((bits & BIT_WIFI_RESETTING) == 0U)) {
                    DieuKhienBuzzer(false);
                }
                ESP_LOGI(TAG, "Status -> SAFE");
            } else if (effective_level == MUC_CANH_BAO) {
                blink_on = true;
                xTimerChangePeriod(xTimerHieuUng, pdMS_TO_TICKS(EFFECT_PERIOD_WARNING_MS), 0);
                led_buzzer_set_led(LED_COLOR_YELLOW);
                DieuKhienBuzzer(true);
                ESP_LOGW(TAG, "Status -> WARNING");
            } else {
                blink_on = true;
                xTimerChangePeriod(xTimerHieuUng, pdMS_TO_TICKS(EFFECT_PERIOD_DANGER_MS), 0);
                led_buzzer_set_led(LED_COLOR_RED);
                DieuKhienBuzzer(true);
                ESP_LOGE(TAG, "Status -> DANGER!");
            }
        } else {
            if (((wake_bits & BIT_LED_TICK) != 0U) && (effective_level != MUC_AN_TOAN)) {
                blink_on = !blink_on;
            }

            if (effective_level == MUC_AN_TOAN) {
                led_buzzer_set_led(LED_COLOR_GREEN);
                if (!s_manual_beep_active && ((bits & BIT_WIFI_RESETTING) == 0U)) {
                    DieuKhienBuzzer(false);
                }
            } else if (effective_level == MUC_CANH_BAO) {
                led_buzzer_set_led(blink_on ? LED_COLOR_YELLOW : LED_COLOR_OFF);
                DieuKhienBuzzer(blink_on);
            } else {
                led_buzzer_set_led(blink_on ? LED_COLOR_RED : LED_COLOR_OFF);
                DieuKhienBuzzer(true);
            }
        }

        /* 7. Bao hieu cap nhat LCD ngay khi co thay doi thuc su va dong bo Cloud */
        bool ui_changed = sensor_updated || new_incident || (effective_level != prev_level) ||
                          (co_lua != prev_co_lua) || (co_khi != prev_co_khi);
        bool cloud_urgent = new_incident || (effective_level != prev_level) ||
                            (co_lua != prev_co_lua) || (co_khi != prev_co_khi) ||
                            (fabsf(cur_ppm - prev_sync_ppm) >= RMAKER_PPM_REPORT_DELTA);

        if (ui_changed) {
            xEventGroupSetBits(xAlarmEventGroup, BIT_UI_UPDATE);
        }
        if (cloud_urgent) {
            prev_sync_ppm = cur_ppm;
            xEventGroupSetBits(xAlarmEventGroup, BIT_CLOUD_SYNC);
        }

        prev_level = effective_level;
        prev_co_lua = co_lua;
        prev_co_khi = co_khi;
    }
}

/* ========================================================================= *
 * TASK 5 (Priority 2): CAP NHAT MAN HINH 1.54" TFT ST7789 (240x240)
 * ========================================================================= */
static void vTaskHienThiLCD(void *pvParameters)
{
    (void)pvParameters;

    ESP_ERROR_CHECK(display_st7789_init());
    display_st7789_show_boot(PREHEAT_TIME_MS);

    /* Dong bo diem hen khoi dong voi ADC MQ-9 va Cam bien lua */
    xEventGroupSync(xBootSyncGroup, BOOT_BIT_LCD, BOOT_BITS_ALL, portMAX_DELAY);
    xEventGroupSetBits(xAlarmEventGroup, BIT_BOOT_DONE);

    display_st7789_render_monitor_frame();

    TrangThaiHeThong_t snapshot;
    for (;;) {
        EventBits_t ui_bits = xEventGroupWaitBits(
            xAlarmEventGroup,
            BIT_UI_UPDATE | BIT_QR_TIMEOUT,
            pdTRUE,
            pdFALSE,
            pdMS_TO_TICKS(LCD_REFRESH_PERIOD_MS)
        );

        if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
            if ((ui_bits & BIT_QR_TIMEOUT) != 0U) {
                s_system_state.qr_display_active = false;
                ESP_LOGI(TAG, "QR timeout (%d ms) elapsed -> returning to Local Monitor UI",
                         QR_DISPLAY_TIMEOUT_MS);
            }
            snapshot = s_system_state;
            xSemaphoreGive(xStateMutex);

            if (snapshot.wifi_resetting) {
                display_st7789_show_wifi_reset();
            } else if (snapshot.prov_active && snapshot.qr_display_active &&
                       (snapshot.muc_canh_bao == MUC_AN_TOAN)) {
                /* Uu tien man hinh canh bao cuc bo neu dang cho QR ma phat hien chay/khi doc */
                display_st7789_show_qr(snapshot.prov_name, snapshot.prov_pop);
            } else {
                display_st7789_update(&snapshot);
            }
        }
    }
}

/* ========================================================================= *
 * APP_MAIN: KHOI TAO PHAN CUNG & TAI NGUYEN FREERTOS
 * ========================================================================= */
void app_main(void)
{
    ESP_LOGI(TAG, "Booting Fire & Gas Detection System (ESP-IDF + FreeRTOS + RainMaker)...");

    /* 1. Tao Queue, Mutex, Semaphores (Binary + Counting), Event Groups */
    xSensorQueue = xQueueCreate(SENSOR_QUEUE_LEN, sizeof(ThongTinCamBien_t));
    xStateMutex = xSemaphoreCreateMutex();
    xBtnSem = xSemaphoreCreateBinary();
    xAlertSem = xSemaphoreCreateCounting(ALERT_SEM_MAX_COUNT, 0);
    xBootSyncGroup = xEventGroupCreate();
    xAlarmEventGroup = xEventGroupCreate();

    if (xSensorQueue == NULL || xStateMutex == NULL ||
        xBtnSem == NULL || xAlertSem == NULL ||
        xBootSyncGroup == NULL || xAlarmEventGroup == NULL) {
        ESP_LOGE(TAG, "Failed to allocate core FreeRTOS resources!");
        abort();
    }

    /* 2. Tao 5 Software Timers */
    xTimerGiuLua = xTimerCreate("TimerGiuLua",
                                pdMS_TO_TICKS(ALARM_HOLD_TIME_MS),
                                pdFALSE, NULL, prvTimerGiuLuaCallback);
    xTimerGiuKhi = xTimerCreate("TimerGiuKhi",
                                pdMS_TO_TICKS(ALARM_HOLD_TIME_MS),
                                pdFALSE, NULL, prvTimerGiuKhiCallback);
    xTimerHieuUng = xTimerCreate("TimerHieuUng",
                                 pdMS_TO_TICKS(EFFECT_PERIOD_WARNING_MS),
                                 pdTRUE, NULL, prvTimerHieuUngCallback);
    xTimerDebounceBtn = xTimerCreate("TimerDebounceBtn",
                                     pdMS_TO_TICKS(BTN_DEBOUNCE_MS),
                                     pdFALSE, NULL, prvTimerDebounceBtnCallback);
    xTimerQrTimeout = xTimerCreate("TimerQrTimeout",
                                   pdMS_TO_TICKS(QR_DISPLAY_TIMEOUT_MS),
                                   pdFALSE, NULL, prvTimerQrTimeoutCallback);

    if (xTimerGiuLua == NULL || xTimerGiuKhi == NULL || xTimerHieuUng == NULL ||
        xTimerDebounceBtn == NULL || xTimerQrTimeout == NULL) {
        ESP_LOGE(TAG, "Failed to create Software Timers!");
        abort();
    }

    s_system_state.nguong_khi_bao = KHI_NGUONG_BAO;
    s_system_state.nguong_khi_tat = KHI_NGUONG_TAT;

    /* 3. Khoi tao phan cung LED Strip, Buzzer, ADC (MQ-9) */
    ESP_ERROR_CHECK(led_buzzer_init());
    led_buzzer_set_led(LED_COLOR_BLUE_BOOT);
    DieuKhienBuzzer(false);

    ESP_ERROR_CHECK(sensor_adc_init());

    /* 4. Cau hinh GPIO cam bien lua va nut nhan GPIO9 (tam tat ngat den khi boot xong) */
    gpio_config_t flame_cfg = {
        .pin_bit_mask = (1ULL << PIN_FLAME_SENSOR),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&flame_cfg));

    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << PIN_USER_BTN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn_cfg));

    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_FLAME_SENSOR, flame_gpio_isr_handler, NULL));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_USER_BTN, btn_gpio_isr_handler, NULL));

    /* 5. Tao 5 FreeRTOS Tasks cuc bo (Task thu 6 la vTaskRainMaker) */
    bool tasks_ok = true;
    tasks_ok = tasks_ok && (xTaskCreate(vTaskXuLyLua,       "XuLy_Lua",      TASK_STACK_FLAME,  NULL, TASK_PRIO_FLAME,  &xTaskLuaHandle) == pdPASS);
    tasks_ok = tasks_ok && (xTaskCreate(vTaskXuLyTrungTam,  "XuLy_TrungTam", TASK_STACK_CENTER, NULL, TASK_PRIO_CENTER, NULL) == pdPASS);
    tasks_ok = tasks_ok && (xTaskCreate(vTaskDocCamBienKhi, "Doc_MQ9",       TASK_STACK_MQ9,    NULL, TASK_PRIO_MQ9,    NULL) == pdPASS);
    tasks_ok = tasks_ok && (xTaskCreate(vTaskXuLyNutNhan,   "XuLy_NutNhan",  TASK_STACK_BTN,    NULL, TASK_PRIO_BTN,    NULL) == pdPASS);
    tasks_ok = tasks_ok && (xTaskCreate(vTaskHienThiLCD,    "HienThi_LCD",   TASK_STACK_LCD,    NULL, TASK_PRIO_LCD,    NULL) == pdPASS);

    if (!tasks_ok || xTaskLuaHandle == NULL) {
        ESP_LOGE(TAG, "Failed to create local FreeRTOS tasks!");
        abort();
    }

    ESP_LOGI(TAG, "Initialized 5 local tasks, 5 timers, Mutex, xBtnSem, xAlertSem, 2 Event Groups, Queue.");

    /* 6. Khoi dong ESP RainMaker & BLE Provisioning o uu tien thap (Task 6: vTaskRainMaker) */
    const rainmaker_app_ctx_t rm_ctx = {
        .system_state = &s_system_state,
        .state_mutex = xStateMutex,
        .alert_sem = xAlertSem,
        .alarm_event_group = xAlarmEventGroup,
        .qr_timeout_timer = xTimerQrTimeout,
    };
    esp_err_t rm_err = rainmaker_app_start(&rm_ctx);
    if (rm_err != ESP_OK) {
        ESP_LOGE(TAG, "ESP RainMaker init failed (%s) - local safety monitoring remains active!",
                 esp_err_to_name(rm_err));
    }
}
