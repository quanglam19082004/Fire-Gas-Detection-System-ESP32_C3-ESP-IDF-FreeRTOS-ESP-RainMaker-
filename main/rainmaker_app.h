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
    EventGroupHandle_t alarm_event_group;
    TimerHandle_t mute_timeout_timer;
    TimerHandle_t qr_timeout_timer;
} rainmaker_app_ctx_t;

/**
 * @brief Initialize ESP RainMaker Node/Device (7 parameters), BLE Provisioning,
 *        and launch vTaskRainMaker at low priority (Offline-First).
 */
esp_err_t rainmaker_app_start(const rainmaker_app_ctx_t *ctx);

/**
 * @brief Shared non-blocking Wi-Fi reset request for both BOOT button (>=5s)
 *        and the RainMaker App "Disconnect WiFi" trigger.
 */
void rainmaker_app_request_wifi_reset(void);

#endif /* RAINMAKER_APP_H */
