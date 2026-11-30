#ifndef RAINMAKER_APP_H
#define RAINMAKER_APP_H

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include "freertos/timers.h"
#include "esp_err.h"
#include "app_types.h"

typedef struct {
    TrangThaiHeThong_t *system_state;
    SemaphoreHandle_t state_mutex;
    SemaphoreHandle_t alert_sem;
    EventGroupHandle_t alarm_event_group;
    TimerHandle_t qr_timeout_timer;
} rainmaker_app_ctx_t;

/**
 * @brief Initialize ESP RainMaker Node/Device (7 parameters), BLE Provisioning,
 *        and launch vTaskRainMaker at Priority 1 (Offline-First).
 */
esp_err_t rainmaker_app_start(const rainmaker_app_ctx_t *ctx);

/**
 * @brief Shared Wi-Fi reset executor (calls esp_rmaker_wifi_reset(0, 2) with NVS fallback).
 */
esp_err_t rainmaker_app_trigger_wifi_reset(void);

/**
 * @brief Non-blocking Wi-Fi reset request used from MQTT write callback.
 */
void rainmaker_app_request_wifi_reset(void);

#endif /* RAINMAKER_APP_H */
