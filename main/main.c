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
#include "display_gc9a01.h"
#include "rainmaker_app.h"

static const char *TAG = "HE_THONG_BAO_CHAY";

/* ========================================================================= *
 * TAI NGUYEN FREERTOS
 * ========================================================================= */
static TaskHandle_t xTaskLuaHandle = NULL;
static QueueHandle_t xSensorQueue = NULL;
static SemaphoreHandle_t xStateMutex = NULL;
static SemaphoreHandle_t xMuteBtnSem = NULL;
static SemaphoreHandle_t xLogEventSem = NULL;
static EventGroupHandle_t xBootSyncGroup = NULL;
static EventGroupHandle_t xAlarmEventGroup = NULL;

static TimerHandle_t xTimerGiuLua = NULL;
static TimerHandle_t xTimerGiuKhi = NULL;
static TimerHandle_t xTimerHieuUng = NULL;
static TimerHandle_t xTimerDebounceMute = NULL;
static TimerHandle_t xTimerMuteTimeout = NULL;
static TimerHandle_t xTimerQrTimeout = NULL;

/* ========================================================================= *
 * DU LIEU CHIA SE & RING-BUFFER LOG SU CO (BAO VE BOI xStateMutex)
 * ========================================================================= */
static TrangThaiHeThong_t s_system_state = {0};
static TickType_t s_tick_lua_cuoi = 0;
static TickType_t s_tick_khi_cuoi = 0;

static SuCoLogEntry_t s_log_ring[LOG_RING_BUFFER_SIZE];
static uint32_t s_log_head = 0;
static uint32_t s_log_total_stored = 0;
static uint32_t s_pending_read_idx = 0;
static uint32_t s_pending_count = 0;

static const char *level_to_str(MucCanhBao_t level)
{
    switch (level) {
        case MUC_AN_TOAN:   return "SAFE";
        case MUC_CANH_BAO:  return "WARNING";
        case MUC_NGUY_HIEM: return "DANGER";
        default:            return "UNKNOWN";
    }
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

static void mute_gpio_isr_handler(void *arg)
{
    (void)arg;
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    if (xTimerDebounceMute != NULL) {
        xTimerResetFromISR(xTimerDebounceMute, &xHigherPriorityTaskWoken);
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

static void prvTimerDebounceMuteCallback(TimerHandle_t xTimer)
{
    (void)xTimer;
    if (gpio_get_level(PIN_MUTE_BTN) == MUTE_BTN_ACTIVE_LEVEL) {
        (void)xSemaphoreGive(xMuteBtnSem);
    }
}

static void prvTimerMuteTimeoutCallback(TimerHandle_t xTimer)
{
    (void)xTimer;
    xEventGroupClearBits(xAlarmEventGroup, BIT_MUTE);
    xEventGroupSetBits(xAlarmEventGroup, BIT_CENTER_EVAL | BIT_UI_UPDATE | BIT_CLOUD_SYNC);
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
        if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
            s_tick_lua_cuoi = xTaskGetTickCount();
            xSemaphoreGive(xStateMutex);
        }
        xTimerReset(xTimerGiuLua, 0);
        xEventGroupSetBits(xAlarmEventGroup, BIT_LUA | BIT_GIU_LUA | BIT_CENTER_EVAL);
        ESP_LOGW(TAG, "Cam bien lua: PHAT HIEN LUA ngay khi vao che do giam sat!");
    }

    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        /* Doc ngay muc GPIO de bat kip tia lua loe nhanh */
        if (gpio_get_level(PIN_FLAME_SENSOR) == FLAME_ACTIVE_LEVEL) {
            if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
                s_tick_lua_cuoi = xTaskGetTickCount();
                xSemaphoreGive(xStateMutex);
            }
            xTimerReset(xTimerGiuLua, 0);
            xEventGroupSetBits(xAlarmEventGroup, BIT_LUA | BIT_GIU_LUA | BIT_CENTER_EVAL);
            if (!last_flame) {
                last_flame = true;
                ESP_LOGW(TAG, "Cam bien lua: PHAT HIEN LUA (giu hien thi %d ms)!", ALARM_HOLD_TIME_MS);
            }
            vTaskDelay(pdMS_TO_TICKS(FLAME_DEBOUNCE_MS));
        } else {
            /* Loc nhieu ngan truoc khi xoa BIT_LUA tuc thoi; TUYET DOI khong xoa BIT_GIU_LUA */
            vTaskDelay(pdMS_TO_TICKS(FLAME_DEBOUNCE_MS));
            if (gpio_get_level(PIN_FLAME_SENSOR) == FLAME_ACTIVE_LEVEL) {
                if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
                    s_tick_lua_cuoi = xTaskGetTickCount();
                    xSemaphoreGive(xStateMutex);
                }
                xTimerReset(xTimerGiuLua, 0);
                xEventGroupSetBits(xAlarmEventGroup, BIT_LUA | BIT_GIU_LUA | BIT_CENTER_EVAL);
                last_flame = true;
            } else if (last_flame) {
                last_flame = false;
                xTimerReset(xTimerGiuLua, 0);
                xEventGroupClearBits(xAlarmEventGroup, BIT_LUA);
                xEventGroupSetBits(xAlarmEventGroup, BIT_CENTER_EVAL);
                ESP_LOGI(TAG, "Cam bien lua: Tia lua tat (giu canh bao %d ms)", ALARM_HOLD_TIME_MS);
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

    ESP_LOGI(TAG, "Dang lam nong cam bien khi MQ-9 (%d ms)...", PREHEAT_TIME_MS);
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
                ESP_LOGW(TAG, "xSensorQueue day khi gui du lieu MQ-9");
            }
        }

        vTaskDelayUntil(&xLastWakeTime, pdMS_TO_TICKS(MQ9_READ_PERIOD_MS));
    }
}

/* ========================================================================= *
 * TASK 3 (Priority 3): XU LY NUT NHAN BOOT / MUTE (<3s MUTE, >=5s RESET WIFI)
 * ========================================================================= */
static void vTaskXuLyNutMute(void *pvParameters)
{
    (void)pvParameters;

    xEventGroupWaitBits(xAlarmEventGroup, BIT_BOOT_DONE, pdFALSE, pdTRUE, portMAX_DELAY);
    gpio_set_intr_type(PIN_MUTE_BTN, GPIO_INTR_NEGEDGE);
    gpio_intr_enable(PIN_MUTE_BTN);

    for (;;) {
        if (xSemaphoreTake(xMuteBtnSem, portMAX_DELAY) == pdTRUE) {
            gpio_intr_disable(PIN_MUTE_BTN);

            uint32_t held_ms = MUTE_DEBOUNCE_MS;
            bool reset_triggered = false;

            while (gpio_get_level(PIN_MUTE_BTN) == MUTE_BTN_ACTIVE_LEVEL) {
                if (held_ms >= BOOT_RESET_HOLD_MS) {
                    reset_triggered = true;
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(BOOT_RESET_POLL_MS));
                held_ms += BOOT_RESET_POLL_MS;
            }

            if (reset_triggered) {
                ESP_LOGW(TAG, "BOOT button held >= %d ms: Requesting Wi-Fi reset & reboot!", BOOT_RESET_HOLD_MS);
                rainmaker_app_request_wifi_reset();

                while (gpio_get_level(PIN_MUTE_BTN) == MUTE_BTN_ACTIVE_LEVEL) {
                    vTaskDelay(pdMS_TO_TICKS(50));
                }
            } else if (held_ms < 3000U) {
                EventBits_t bits = xEventGroupGetBits(xAlarmEventGroup);
                bool currently_muted = (bits & BIT_MUTE) != 0U;

                if (currently_muted) {
                    xEventGroupClearBits(xAlarmEventGroup, BIT_MUTE);
                    xTimerStop(xTimerMuteTimeout, 0);
                    ESP_LOGI(TAG, "Nut Mute: Da TAT che do Mute (coi hoat dong binh thuong)");
                } else {
                    xEventGroupSetBits(xAlarmEventGroup, BIT_MUTE);
                    xTimerReset(xTimerMuteTimeout, 0);
                    ESP_LOGI(TAG, "Nut Mute: Da BAT che do Mute tam thoi (%d ms)", MUTE_TIMEOUT_MS);
                }

                xEventGroupSetBits(xAlarmEventGroup, BIT_CENTER_EVAL | BIT_UI_UPDATE | BIT_CLOUD_SYNC);
            } else {
                ESP_LOGI(TAG, "Nhan giu %lu ms: Bo qua (giu >= %d ms de reset Wi-Fi)",
                         (unsigned long)held_ms, BOOT_RESET_HOLD_MS);
            }

            while (xSemaphoreTake(xMuteBtnSem, 0) == pdTRUE) {
                /* Xoa semaphore du neu phat sinh nhieu nha phim */
            }
            vTaskDelay(pdMS_TO_TICKS(30));
            gpio_intr_enable(PIN_MUTE_BTN);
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
    ESP_LOGI(TAG, "He thong buoc vao che do giam sat (MQ-9 + Cam bien lua)!");

    float cur_ppm = 0.0f;
    float prev_sync_ppm = 0.0f;
    bool prev_co_lua_tuc_thoi = false;
    bool prev_co_lua = false;
    bool prev_co_khi = false;
    bool prev_muted = false;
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
                    if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
                        s_tick_khi_cuoi = xTaskGetTickCount();
                        xSemaphoreGive(xStateMutex);
                    }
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
        bool is_muted = (bits & BIT_MUTE) != 0U;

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

        /* 4. Xac dinh su kien can ghi log qua Counting Semaphore */
        bool new_flame = (co_lua_tuc_thoi && !prev_co_lua_tuc_thoi) || (co_lua && !prev_co_lua);
        bool enter_warning = (effective_level == MUC_CANH_BAO && prev_level == MUC_AN_TOAN);
        bool enter_danger = (effective_level == MUC_NGUY_HIEM && prev_level != MUC_NGUY_HIEM);
        bool should_log = (enter_warning || enter_danger || new_flame);

        /* 5. Cap nhat trang thai dung chung duoc bao ve bang xStateMutex */
        if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
            TickType_t now_tick = xTaskGetTickCount();
            (void)s_tick_lua_cuoi;
            (void)s_tick_khi_cuoi;

            s_system_state.ppm = cur_ppm;
            s_system_state.co_lua = co_lua;
            s_system_state.co_khi = co_khi;
            s_system_state.muc_canh_bao = effective_level;
            s_system_state.is_muted = is_muted;

            if (should_log) {
                s_system_state.so_lan_su_co++;
                s_log_ring[s_log_head].incident_id = s_system_state.so_lan_su_co;
                s_log_ring[s_log_head].timestamp_ticks = now_tick;
                s_log_ring[s_log_head].muc_canh_bao = effective_level;
                s_log_ring[s_log_head].co_lua = co_lua;
                s_log_ring[s_log_head].co_khi = co_khi;
                s_log_ring[s_log_head].ppm = cur_ppm;

                s_log_head = (s_log_head + 1U) % LOG_RING_BUFFER_SIZE;
                if (s_log_total_stored < LOG_RING_BUFFER_SIZE) {
                    s_log_total_stored++;
                }
                if (s_pending_count < LOG_RING_BUFFER_SIZE) {
                    s_pending_count++;
                } else {
                    s_pending_read_idx = (s_pending_read_idx + 1U) % LOG_RING_BUFFER_SIZE;
                }
            }
            xSemaphoreGive(xStateMutex);
        }

        if (should_log) {
            (void)xSemaphoreGive(xLogEventSem);
        }

        /* 6. Dieu khien hieu ung LED Strip & Buzzer qua xTimerHieuUng */
        if (effective_level != prev_level) {
            if (effective_level == MUC_AN_TOAN) {
                if (xTimerIsTimerActive(xTimerHieuUng) != pdFALSE) {
                    xTimerStop(xTimerHieuUng, 0);
                }
                blink_on = false;
                led_buzzer_set_led(LED_COLOR_GREEN);
                DieuKhienBuzzer(false);
                ESP_LOGI(TAG, "Trang thai -> AN TOAN");
            } else if (effective_level == MUC_CANH_BAO) {
                blink_on = true;
                xTimerChangePeriod(xTimerHieuUng, pdMS_TO_TICKS(EFFECT_PERIOD_WARNING_MS), 0);
                led_buzzer_set_led(LED_COLOR_YELLOW);
                DieuKhienBuzzer(!is_muted);
                ESP_LOGW(TAG, "Trang thai -> CANH BAO (WARNING)");
            } else {
                blink_on = true;
                xTimerChangePeriod(xTimerHieuUng, pdMS_TO_TICKS(EFFECT_PERIOD_DANGER_MS), 0);
                led_buzzer_set_led(LED_COLOR_RED);
                DieuKhienBuzzer(!is_muted);
                ESP_LOGE(TAG, "Trang thai -> NGUY HIEM (DANGER)!");
            }
        } else {
            if (((wake_bits & BIT_LED_TICK) != 0U) && (effective_level != MUC_AN_TOAN)) {
                blink_on = !blink_on;
            }

            if (effective_level == MUC_AN_TOAN) {
                led_buzzer_set_led(LED_COLOR_GREEN);
                if ((bits & BIT_WIFI_RESETTING) == 0U) {
                    DieuKhienBuzzer(false);
                }
            } else if (effective_level == MUC_CANH_BAO) {
                led_buzzer_set_led(blink_on ? LED_COLOR_YELLOW : LED_COLOR_OFF);
                DieuKhienBuzzer((!is_muted) && blink_on);
            } else {
                led_buzzer_set_led(blink_on ? LED_COLOR_RED : LED_COLOR_OFF);
                DieuKhienBuzzer(!is_muted);
            }
        }

        /* 7. Bao hieu cap nhat LCD ngay khi co thay doi thuc su va dong bo Cloud */
        bool ui_changed = sensor_updated || should_log || (effective_level != prev_level) ||
                          (co_lua != prev_co_lua) || (co_khi != prev_co_khi) || (is_muted != prev_muted);
        bool cloud_urgent = should_log || (effective_level != prev_level) ||
                            (co_lua != prev_co_lua) || (co_khi != prev_co_khi) ||
                            (is_muted != prev_muted) ||
                            (fabsf(cur_ppm - prev_sync_ppm) >= RMAKER_PPM_REPORT_DELTA);

        if (ui_changed) {
            xEventGroupSetBits(xAlarmEventGroup, BIT_UI_UPDATE);
        }
        if (cloud_urgent) {
            prev_sync_ppm = cur_ppm;
            xEventGroupSetBits(xAlarmEventGroup, BIT_CLOUD_SYNC);
        }

        prev_level = effective_level;
        prev_co_lua_tuc_thoi = co_lua_tuc_thoi;
        prev_co_lua = co_lua;
        prev_co_khi = co_khi;
        prev_muted = is_muted;
    }
}

/* ========================================================================= *
 * TASK 5 (Priority 2): CAP NHAT MAN HINH TRON GC9A01
 * ========================================================================= */
static void vTaskHienThiLCD(void *pvParameters)
{
    (void)pvParameters;

    ESP_ERROR_CHECK(display_gc9a01_init());
    display_gc9a01_show_boot(PREHEAT_TIME_MS);

    /* Dong bo diem hen khoi dong voi ADC MQ-9 va Cam bien lua */
    xEventGroupSync(xBootSyncGroup, BOOT_BIT_LCD, BOOT_BITS_ALL, portMAX_DELAY);
    xEventGroupSetBits(xAlarmEventGroup, BIT_BOOT_DONE);

    display_gc9a01_render_monitor_frame();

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
                display_gc9a01_show_wifi_reset();
            } else if (snapshot.prov_active && snapshot.qr_display_active &&
                       (snapshot.muc_canh_bao == MUC_AN_TOAN)) {
                /* Uu tien man hinh canh bao cuc bo neu dang cho QR ma phat hien chay/khi doc */
                display_gc9a01_show_qr(snapshot.prov_name, snapshot.prov_pop);
            } else {
                display_gc9a01_update(&snapshot);
            }
        }
    }
}

/* ========================================================================= *
 * TASK 6 (Priority 1): GHI LOG SU CO (COUNTING SEMAPHORE + RING BUFFER)
 * ========================================================================= */
static void vTaskGhiLogSuCo(void *pvParameters)
{
    (void)pvParameters;

    SuCoLogEntry_t latest;
    SuCoLogEntry_t table_copy[LOG_RING_BUFFER_SIZE];
    uint32_t table_count = 0;

    for (;;) {
        if (xSemaphoreTake(xLogEventSem, portMAX_DELAY) == pdTRUE) {
            bool has_entry = false;

            if (xSemaphoreTake(xStateMutex, portMAX_DELAY) == pdTRUE) {
                if (s_pending_count > 0U) {
                    latest = s_log_ring[s_pending_read_idx];
                    s_pending_read_idx = (s_pending_read_idx + 1U) % LOG_RING_BUFFER_SIZE;
                    s_pending_count--;
                    has_entry = true;
                }

                table_count = s_log_total_stored;
                uint32_t start = (s_log_total_stored < LOG_RING_BUFFER_SIZE) ? 0U : s_log_head;
                for (uint32_t i = 0; i < table_count; i++) {
                    table_copy[i] = s_log_ring[(start + i) % LOG_RING_BUFFER_SIZE];
                }
                xSemaphoreGive(xStateMutex);
            }

            if (has_entry) {
                uint32_t sec = (uint32_t)(latest.timestamp_ticks / configTICK_RATE_HZ);
                uint32_t cs = (uint32_t)((latest.timestamp_ticks % configTICK_RATE_HZ) * 100U / configTICK_RATE_HZ);

                printf("\n[INCIDENT #%lu] Tick=%lu (%lu.%02lus) | Level=%s | Flame=%d | MQ9=%.1f ppm\n",
                       (unsigned long)latest.incident_id,
                       (unsigned long)latest.timestamp_ticks,
                       (unsigned long)sec,
                       (unsigned long)cs,
                       level_to_str(latest.muc_canh_bao),
                       latest.co_lua ? 1 : 0,
                       latest.ppm);

                printf("+----+----------+------------+-------+-----+----------+\n");
                printf("| ID |   Tick   |   Level    | Flame | Gas |   MQ-9   |\n");
                printf("+----+----------+------------+-------+-----+----------+\n");
                for (uint32_t i = 0; i < table_count; i++) {
                    const SuCoLogEntry_t *e = &table_copy[i];
                    printf("| %2lu | %8lu | %-10s | %-5s | %-3s | %5.1fppm |\n",
                           (unsigned long)e->incident_id,
                           (unsigned long)e->timestamp_ticks,
                           level_to_str(e->muc_canh_bao),
                           e->co_lua ? "YES" : "NO",
                           e->co_khi ? "YES" : "NO",
                           e->ppm);
                }
                printf("+----+----------+------------+-------+-----+----------+\n");
            }
        }
    }
}

/* ========================================================================= *
 * APP_MAIN: KHOI TAO PHAN CUNG & TAI NGUYEN FREERTOS
 * ========================================================================= */
void app_main(void)
{
    ESP_LOGI(TAG, "Khoi dong He thong Phat hien Chay No (ESP-IDF + FreeRTOS)...");

    /* 1. Tao Queue, Mutex, Semaphores, Event Groups */
    xSensorQueue = xQueueCreate(SENSOR_QUEUE_LEN, sizeof(ThongTinCamBien_t));
    xStateMutex = xSemaphoreCreateMutex();
    xMuteBtnSem = xSemaphoreCreateBinary();
    xLogEventSem = xSemaphoreCreateCounting(LOG_SEM_MAX_COUNT, 0);
    xBootSyncGroup = xEventGroupCreate();
    xAlarmEventGroup = xEventGroupCreate();

    if (xSensorQueue == NULL || xStateMutex == NULL ||
        xMuteBtnSem == NULL || xLogEventSem == NULL ||
        xBootSyncGroup == NULL || xAlarmEventGroup == NULL) {
        ESP_LOGE(TAG, "Loi cap phat tai nguyen FreeRTOS co ban!");
        abort();
    }

    /* 2. Tao Software Timers */
    xTimerGiuLua = xTimerCreate("TimerGiuLua",
                                pdMS_TO_TICKS(ALARM_HOLD_TIME_MS),
                                pdFALSE, NULL, prvTimerGiuLuaCallback);
    xTimerGiuKhi = xTimerCreate("TimerGiuKhi",
                                pdMS_TO_TICKS(ALARM_HOLD_TIME_MS),
                                pdFALSE, NULL, prvTimerGiuKhiCallback);
    xTimerHieuUng = xTimerCreate("TimerHieuUng",
                                 pdMS_TO_TICKS(EFFECT_PERIOD_WARNING_MS),
                                 pdTRUE, NULL, prvTimerHieuUngCallback);
    xTimerDebounceMute = xTimerCreate("TimerDebounceMute",
                                      pdMS_TO_TICKS(MUTE_DEBOUNCE_MS),
                                      pdFALSE, NULL, prvTimerDebounceMuteCallback);
    xTimerMuteTimeout = xTimerCreate("TimerMuteTimeout",
                                     pdMS_TO_TICKS(MUTE_TIMEOUT_MS),
                                     pdFALSE, NULL, prvTimerMuteTimeoutCallback);
    xTimerQrTimeout = xTimerCreate("TimerQrTimeout",
                                   pdMS_TO_TICKS(QR_DISPLAY_TIMEOUT_MS),
                                   pdFALSE, NULL, prvTimerQrTimeoutCallback);

    if (xTimerGiuLua == NULL || xTimerGiuKhi == NULL || xTimerHieuUng == NULL ||
        xTimerDebounceMute == NULL || xTimerMuteTimeout == NULL || xTimerQrTimeout == NULL) {
        ESP_LOGE(TAG, "Loi tao Software Timers!");
        abort();
    }

    s_system_state.nguong_khi_bao = KHI_NGUONG_BAO;
    s_system_state.nguong_khi_tat = KHI_NGUONG_TAT;

    /* 3. Khoi tao phan cung LED Strip, Buzzer, ADC (MQ-9) */
    ESP_ERROR_CHECK(led_buzzer_init());
    led_buzzer_set_led(LED_COLOR_BLUE_BOOT);
    DieuKhienBuzzer(false);

    ESP_ERROR_CHECK(sensor_adc_init());

    /* 4. Cau hinh GPIO cam bien lua va nut nhan Mute (tam tat ngat den khi boot xong) */
    gpio_config_t flame_cfg = {
        .pin_bit_mask = (1ULL << PIN_FLAME_SENSOR),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&flame_cfg));

    gpio_config_t mute_cfg = {
        .pin_bit_mask = (1ULL << PIN_MUTE_BTN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&mute_cfg));

    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_FLAME_SENSOR, flame_gpio_isr_handler, NULL));
    ESP_ERROR_CHECK(gpio_isr_handler_add(PIN_MUTE_BTN, mute_gpio_isr_handler, NULL));

    /* 5. Tao 6 FreeRTOS Tasks voi phan tang uu tien va stack toi thieu 3072-4096 bytes */
    bool tasks_ok = true;
    tasks_ok = tasks_ok && (xTaskCreate(vTaskXuLyLua,       "XuLy_Lua",      TASK_STACK_FLAME,  NULL, TASK_PRIO_FLAME,  &xTaskLuaHandle) == pdPASS);
    tasks_ok = tasks_ok && (xTaskCreate(vTaskXuLyTrungTam,  "XuLy_TrungTam", TASK_STACK_CENTER, NULL, TASK_PRIO_CENTER, NULL) == pdPASS);
    tasks_ok = tasks_ok && (xTaskCreate(vTaskDocCamBienKhi, "Doc_MQ9",       TASK_STACK_MQ9,    NULL, TASK_PRIO_MQ9,    NULL) == pdPASS);
    tasks_ok = tasks_ok && (xTaskCreate(vTaskXuLyNutMute,   "XuLy_Mute",     TASK_STACK_MUTE,   NULL, TASK_PRIO_MUTE,   NULL) == pdPASS);
    tasks_ok = tasks_ok && (xTaskCreate(vTaskHienThiLCD,    "HienThi_LCD",   TASK_STACK_LCD,    NULL, TASK_PRIO_LCD,    NULL) == pdPASS);
    tasks_ok = tasks_ok && (xTaskCreate(vTaskGhiLogSuCo,    "GhiLog_SuCo",   TASK_STACK_LOG,    NULL, TASK_PRIO_LOG,    NULL) == pdPASS);

    if (!tasks_ok || xTaskLuaHandle == NULL) {
        ESP_LOGE(TAG, "Loi tao FreeRTOS Tasks!");
        abort();
    }

    ESP_LOGI(TAG, "Da khoi tao 6 Tasks cuc bo, 5 Software Timers, Mutex, 2 Semaphores, 2 Event Groups va Queue.");

    /* 6. Khoi dong ESP RainMaker & BLE Provisioning o uu tien thap (Offline-First) */
    const rainmaker_app_ctx_t rm_ctx = {
        .system_state = &s_system_state,
        .state_mutex = xStateMutex,
        .alarm_event_group = xAlarmEventGroup,
        .mute_timeout_timer = xTimerMuteTimeout,
        .qr_timeout_timer = xTimerQrTimeout,
    };
    esp_err_t rm_err = rainmaker_app_start(&rm_ctx);
    if (rm_err != ESP_OK) {
        ESP_LOGE(TAG, "Khoi tao ESP RainMaker that bai (%s) - Van duy tri giam sat an toan cuc bo!",
                 esp_err_to_name(rm_err));
    }
}
