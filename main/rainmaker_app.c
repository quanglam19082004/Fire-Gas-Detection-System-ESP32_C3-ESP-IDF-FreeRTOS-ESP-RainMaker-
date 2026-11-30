#include "rainmaker_app.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include <esp_rmaker_core.h>
#include <esp_rmaker_standard_types.h>
#include <esp_rmaker_standard_params.h>
#include <esp_rmaker_standard_services.h>
#include <esp_rmaker_common_events.h>
#include <esp_rmaker_system_ctrl.h>
#include <network_provisioning/manager.h>
#include <network_provisioning/scheme_ble.h>

#include "app_config.h"
#include "led_buzzer.h"

static const char *TAG = "RAINMAKER_APP";

static rainmaker_app_ctx_t s_ctx = {0};

static TaskHandle_t s_rmaker_task_handle = NULL;
static esp_rmaker_device_t *s_device = NULL;
static esp_rmaker_param_t *s_param_status = NULL;
static esp_rmaker_param_t *s_param_flame = NULL;
static esp_rmaker_param_t *s_param_gas_ppm = NULL;
static esp_rmaker_param_t *s_param_incidents = NULL;
static esp_rmaker_param_t *s_param_gas_threshold = NULL;
static esp_rmaker_param_t *s_param_reset_events = NULL;
static esp_rmaker_param_t *s_param_disconnect_wifi = NULL;

static char s_prov_name[20] = {0};
static char s_prov_pop[16] = {0};
static volatile bool s_prov_running = false;
static volatile bool s_pending_prov_deinit = false;
static volatile bool s_force_full_sync = false;
static volatile bool s_wifi_reset_in_progress = false;

static const char *prv_level_to_rmaker_str(MucCanhBao_t level)
{
    switch (level) {
        case MUC_AN_TOAN:   return "SAFE";
        case MUC_CANH_BAO:  return "WARNING";
        case MUC_NGUY_HIEM: return "DANGER!";
        default:            return "UNKNOWN";
    }
}

static float prv_calc_gas_off_threshold(float on_threshold)
{
    return (on_threshold > 2.0f) ? (on_threshold - 1.0f) : (on_threshold * 0.8f);
}

static void prv_apply_gas_threshold(float val)
{
    if (val < RMAKER_GAS_THRESHOLD_MIN) {
        val = RMAKER_GAS_THRESHOLD_MIN;
    } else if (val > RMAKER_GAS_THRESHOLD_MAX) {
        val = RMAKER_GAS_THRESHOLD_MAX;
    }

    float off_val = prv_calc_gas_off_threshold(val);
    if (s_ctx.state_mutex != NULL && s_ctx.system_state != NULL &&
        xSemaphoreTake(s_ctx.state_mutex, portMAX_DELAY) == pdTRUE) {
        s_ctx.system_state->nguong_khi_bao = val;
        s_ctx.system_state->nguong_khi_tat = off_val;
        xSemaphoreGive(s_ctx.state_mutex);
    }

    ESP_LOGI(TAG, "Dynamic gas threshold updated: alarm >= %.1f ppm | clear <= %.1f ppm", val, off_val);
}

static void prv_set_prov_state(bool active, bool qr_active, const char *name, const char *pop)
{
    if (s_ctx.state_mutex != NULL && s_ctx.system_state != NULL &&
        xSemaphoreTake(s_ctx.state_mutex, portMAX_DELAY) == pdTRUE) {
        s_ctx.system_state->prov_active = active;
        s_ctx.system_state->qr_display_active = qr_active;
        if (name != NULL) {
            snprintf(s_ctx.system_state->prov_name, sizeof(s_ctx.system_state->prov_name), "%s", name);
        }
        if (pop != NULL) {
            snprintf(s_ctx.system_state->prov_pop, sizeof(s_ctx.system_state->prov_pop), "%s", pop);
        }
        xSemaphoreGive(s_ctx.state_mutex);
    }

    if (s_ctx.alarm_event_group != NULL) {
        if (active) {
            xEventGroupClearBits(s_ctx.alarm_event_group, BIT_QR_TIMEOUT);
            xEventGroupSetBits(s_ctx.alarm_event_group, BIT_PROV_ACTIVE | BIT_UI_UPDATE);
        } else {
            xEventGroupClearBits(s_ctx.alarm_event_group, BIT_PROV_ACTIVE | BIT_QR_TIMEOUT);
            xEventGroupSetBits(s_ctx.alarm_event_group, BIT_UI_UPDATE);
        }
    }
}

static void prv_set_cloud_online(bool online)
{
    if (s_ctx.state_mutex != NULL && s_ctx.system_state != NULL &&
        xSemaphoreTake(s_ctx.state_mutex, portMAX_DELAY) == pdTRUE) {
        s_ctx.system_state->cloud_online = online;
        xSemaphoreGive(s_ctx.state_mutex);
    }

    if (s_ctx.alarm_event_group != NULL) {
        if (online) {
            s_force_full_sync = true;
            xEventGroupSetBits(s_ctx.alarm_event_group, BIT_CLOUD_ONLINE | BIT_UI_UPDATE | BIT_CLOUD_SYNC);
        } else {
            xEventGroupClearBits(s_ctx.alarm_event_group, BIT_CLOUD_ONLINE);
            xEventGroupSetBits(s_ctx.alarm_event_group, BIT_UI_UPDATE);
        }
    }
}

esp_err_t rainmaker_app_trigger_wifi_reset(void)
{
    esp_err_t err = esp_rmaker_wifi_reset(0, 2);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_rmaker_wifi_reset failed (%s), falling back to esp_wifi_restore + restart",
                 esp_err_to_name(err));
        esp_wifi_restore();
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    }
    return err;
}

void rainmaker_app_request_wifi_reset(void)
{
    if (s_wifi_reset_in_progress) {
        return;
    }
    s_wifi_reset_in_progress = true;

    if (s_ctx.state_mutex != NULL && s_ctx.system_state != NULL &&
        xSemaphoreTake(s_ctx.state_mutex, portMAX_DELAY) == pdTRUE) {
        s_ctx.system_state->wifi_resetting = true;
        s_ctx.system_state->qr_display_active = false;
        xSemaphoreGive(s_ctx.state_mutex);
    }

    if (s_ctx.qr_timeout_timer != NULL) {
        xTimerStop(s_ctx.qr_timeout_timer, 0);
    }

    if (s_ctx.alarm_event_group != NULL) {
        xEventGroupSetBits(s_ctx.alarm_event_group,
                           BIT_WIFI_RESETTING | BIT_UI_UPDATE | BIT_WIFI_RESET_REQ | BIT_CLOUD_SYNC);
    }

    /* Offline-First fallback if RainMaker task was not started */
    if (s_rmaker_task_handle == NULL) {
        vTaskDelay(pdMS_TO_TICKS(150));
        DieuKhienBuzzer(true);
        vTaskDelay(pdMS_TO_TICKS(100));
        DieuKhienBuzzer(false);
        vTaskDelay(pdMS_TO_TICKS(80));
        DieuKhienBuzzer(true);
        vTaskDelay(pdMS_TO_TICKS(100));
        DieuKhienBuzzer(false);
        rainmaker_app_trigger_wifi_reset();
    }
}

static esp_err_t prv_rmaker_write_cb(const esp_rmaker_device_t *device,
                                     const esp_rmaker_param_t *param,
                                     const esp_rmaker_param_val_t val,
                                     void *priv_data,
                                     esp_rmaker_write_ctx_t *ctx)
{
    (void)device;
    (void)priv_data;

    const char *src_str = (ctx != NULL) ? esp_rmaker_device_cb_src_to_str(ctx->src) : "UNKNOWN";
    const char *param_name = esp_rmaker_param_get_name(param);
    ESP_LOGI(TAG, "Write command from %s -> %s", src_str, (param_name != NULL) ? param_name : "(null)");

    if (param == s_param_gas_threshold) {
        float req_val = RMAKER_GAS_THRESHOLD_DEF;
        if (val.type == RMAKER_VAL_TYPE_FLOAT) {
            req_val = val.val.f;
        } else if (val.type == RMAKER_VAL_TYPE_INTEGER) {
            req_val = (float)val.val.i;
        }

        if (req_val < RMAKER_GAS_THRESHOLD_MIN) {
            req_val = RMAKER_GAS_THRESHOLD_MIN;
        } else if (req_val > RMAKER_GAS_THRESHOLD_MAX) {
            req_val = RMAKER_GAS_THRESHOLD_MAX;
        }

        prv_apply_gas_threshold(req_val);
        esp_rmaker_param_update_and_report(param, esp_rmaker_float(req_val));
        return ESP_OK;
    }

    if (param == s_param_reset_events) {
        bool triggered = (val.type == RMAKER_VAL_TYPE_BOOLEAN) ? val.val.b : (val.val.i != 0);
        esp_rmaker_param_update_and_report(param, esp_rmaker_bool(false));
        if (triggered) {
            ESP_LOGI(TAG, "App requested Reset Events -> resetting Incident Count to 0");
            app_reset_event_count();
            if (s_param_incidents != NULL) {
                esp_rmaker_param_update_and_report(s_param_incidents, esp_rmaker_int(0));
            }
        }
        return ESP_OK;
    }

    if (param == s_param_disconnect_wifi) {
        bool triggered = (val.type == RMAKER_VAL_TYPE_BOOLEAN) ? val.val.b : (val.val.i != 0);
        esp_rmaker_param_update_and_report(param, esp_rmaker_bool(false));
        if (triggered) {
            ESP_LOGW(TAG, "App requested Disconnect WiFi -> scheduling Wi-Fi reset & reboot");
            rainmaker_app_request_wifi_reset();
        }
        return ESP_OK;
    }

    return ESP_OK;
}

static void prv_event_handler(void *arg, esp_event_base_t event_base,
                              int32_t event_id, void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_STA_START) {
            if (!s_prov_running) {
                esp_wifi_connect();
            }
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            prv_set_cloud_online(false);
            if (!s_prov_running) {
                ESP_LOGW(TAG, "Wi-Fi disconnected, retrying...");
                esp_wifi_connect();
            }
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Wi-Fi got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        if (s_prov_running) {
            if (s_ctx.qr_timeout_timer != NULL) {
                xTimerStop(s_ctx.qr_timeout_timer, 0);
            }
            prv_set_prov_state(false, false, NULL, NULL);
        }
    } else if (event_base == NETWORK_PROV_EVENT) {
        switch (event_id) {
            case NETWORK_PROV_START:
                ESP_LOGI(TAG, "BLE Provisioning started: %s (PoP: %s)", s_prov_name, s_prov_pop);
                prv_set_prov_state(true, true, s_prov_name, s_prov_pop);
                if (s_ctx.qr_timeout_timer != NULL) {
                    xTimerReset(s_ctx.qr_timeout_timer, 0);
                }
                break;
            case NETWORK_PROV_WIFI_CRED_RECV:
                ESP_LOGI(TAG, "Received Wi-Fi credentials from ESP RainMaker app");
                break;
            case NETWORK_PROV_WIFI_CRED_FAIL: {
                network_prov_wifi_sta_fail_reason_t *reason = (network_prov_wifi_sta_fail_reason_t *)event_data;
                const char *reason_str = (reason != NULL && *reason == NETWORK_PROV_WIFI_STA_AUTH_ERROR)
                                         ? "Auth error" : "AP not found";
                ESP_LOGE(TAG, "Provisioning Wi-Fi connection failed (%s), resetting SM...", reason_str);
                network_prov_mgr_reset_wifi_sm_state_on_failure();
                break;
            }
            case NETWORK_PROV_WIFI_CRED_SUCCESS:
                ESP_LOGI(TAG, "Provisioning Wi-Fi succeeded!");
                break;
            case NETWORK_PROV_END:
                ESP_LOGI(TAG, "BLE Provisioning ended, scheduling BLE RAM release");
                s_prov_running = false;
                s_pending_prov_deinit = true;
                if (s_ctx.qr_timeout_timer != NULL) {
                    xTimerStop(s_ctx.qr_timeout_timer, 0);
                }
                prv_set_prov_state(false, false, NULL, NULL);
                if (s_ctx.alarm_event_group != NULL) {
                    xEventGroupSetBits(s_ctx.alarm_event_group, BIT_CLOUD_SYNC);
                }
                break;
            default:
                break;
        }
    } else if (event_base == RMAKER_COMMON_EVENT) {
        if (event_id == RMAKER_MQTT_EVENT_CONNECTED) {
            ESP_LOGI(TAG, "ESP RainMaker MQTT connected (NET: ON)");
            prv_set_cloud_online(true);
        } else if (event_id == RMAKER_MQTT_EVENT_DISCONNECTED) {
            ESP_LOGW(TAG, "ESP RainMaker MQTT disconnected (NET: OFF)");
            prv_set_cloud_online(false);
        }
    } else if (event_base == RMAKER_EVENT) {
        if (event_id == RMAKER_EVENT_INIT_DONE) {
            ESP_LOGI(TAG, "ESP RainMaker core initialized");
        } else if (event_id == RMAKER_EVENT_CLAIM_STARTED) {
            ESP_LOGI(TAG, "RainMaker Self-Claiming started...");
        } else if (event_id == RMAKER_EVENT_CLAIM_SUCCESSFUL) {
            ESP_LOGI(TAG, "RainMaker Self-Claiming succeeded!");
        } else if (event_id == RMAKER_EVENT_CLAIM_FAILED) {
            ESP_LOGW(TAG, "RainMaker Self-Claiming failed (local safety remains active)");
        }
    }
}

static void vTaskRainMaker(void *pvParameters)
{
    (void)pvParameters;

    TrangThaiHeThong_t snap = {0};
    TrangThaiHeThong_t last_reported = {0};
    bool has_reported = false;

    bool has_alerted = false;
    TickType_t last_alert_tick = 0;
    MucCanhBao_t last_alert_level = MUC_AN_TOAN;
    TickType_t last_periodic_tick = xTaskGetTickCount();

    for (;;) {
        EventBits_t wake_bits = xEventGroupWaitBits(
            s_ctx.alarm_event_group,
            BIT_CLOUD_SYNC | BIT_WIFI_RESET_REQ,
            pdTRUE,
            pdFALSE,
            pdMS_TO_TICKS(RMAKER_REPORT_PERIOD_MS)
        );

        if ((wake_bits & BIT_WIFI_RESET_REQ) != 0U) {
            /* Wait briefly so GC9A01 paints "WIFI RESET / REBOOTING..." and MQTT sends ACK */
            vTaskDelay(pdMS_TO_TICKS(150));
            DieuKhienBuzzer(true);
            vTaskDelay(pdMS_TO_TICKS(100));
            DieuKhienBuzzer(false);
            vTaskDelay(pdMS_TO_TICKS(80));
            DieuKhienBuzzer(true);
            vTaskDelay(pdMS_TO_TICKS(100));
            DieuKhienBuzzer(false);
            rainmaker_app_trigger_wifi_reset();
            continue;
        }

        if (s_pending_prov_deinit) {
            s_pending_prov_deinit = false;
            network_prov_mgr_deinit();
            ESP_LOGI(TAG, "network_prov_mgr deinitialized & BLE memory released.");
        }

        if (s_ctx.state_mutex != NULL && s_ctx.system_state != NULL &&
            xSemaphoreTake(s_ctx.state_mutex, portMAX_DELAY) == pdTRUE) {
            snap = *s_ctx.system_state;
            xSemaphoreGive(s_ctx.state_mutex);
        }

        if (!snap.cloud_online) {
            continue;
        }

        TickType_t now = xTaskGetTickCount();
        bool force = s_force_full_sync || !has_reported;
        bool periodic_due = ((now - last_periodic_tick) >= pdMS_TO_TICKS(RMAKER_REPORT_PERIOD_MS));

        bool level_changed = force || (snap.muc_canh_bao != last_reported.muc_canh_bao);
        bool flame_changed = force || (snap.co_lua != last_reported.co_lua);
        bool ppm_changed   = force || (fabsf(snap.ppm - last_reported.ppm) >= RMAKER_PPM_REPORT_DELTA) ||
                             (periodic_due && fabsf(snap.ppm - last_reported.ppm) >= 0.1f);
        bool cnt_changed   = force || (snap.so_lan_su_co != last_reported.so_lan_su_co);

        bool any_update = false;

        if (level_changed && s_param_status != NULL) {
            esp_rmaker_param_update(s_param_status, esp_rmaker_str(prv_level_to_rmaker_str(snap.muc_canh_bao)));
            any_update = true;
        }
        if (flame_changed && s_param_flame != NULL) {
            esp_rmaker_param_update(s_param_flame, esp_rmaker_bool(snap.co_lua));
            any_update = true;
        }
        if (ppm_changed && s_param_gas_ppm != NULL) {
            esp_rmaker_param_update(s_param_gas_ppm, esp_rmaker_float(snap.ppm));
            any_update = true;
        }
        if (cnt_changed && s_param_incidents != NULL) {
            esp_rmaker_param_update(s_param_incidents, esp_rmaker_int((int)snap.so_lan_su_co));
            any_update = true;
        }

        if (any_update) {
            if (esp_rmaker_report_updated_params() == ESP_OK) {
                last_reported = snap;
                has_reported = true;
                s_force_full_sync = false;
                if (periodic_due) {
                    last_periodic_tick = now;
                }
            }
        } else if (periodic_due) {
            last_periodic_tick = now;
        }

        /* Drain all pending incidents accumulated in Counting Semaphore xAlertSem */
        uint32_t pending_alerts = 0;
        if (s_ctx.alert_sem != NULL) {
            while (xSemaphoreTake(s_ctx.alert_sem, 0) == pdTRUE) {
                pending_alerts++;
            }
        }

        if (pending_alerts == 1U) {
            bool cooldown_ok = (!has_alerted) ||
                               ((now - last_alert_tick) >= pdMS_TO_TICKS(RMAKER_ALERT_COOLDOWN_MS));
            bool escalated = (snap.muc_canh_bao == MUC_NGUY_HIEM) &&
                             (last_alert_level == MUC_CANH_BAO);

            if (cooldown_ok || escalated) {
                char alert_msg[ESP_RMAKER_MAX_ALERT_LEN];
                if (snap.muc_canh_bao == MUC_NGUY_HIEM) {
                    snprintf(alert_msg, sizeof(alert_msg),
                             "DANGER: Flame detected! Gas: %.1f ppm", snap.ppm);
                } else if (snap.muc_canh_bao == MUC_CANH_BAO) {
                    snprintf(alert_msg, sizeof(alert_msg),
                             "WARNING: High gas level (%.1f ppm)", snap.ppm);
                } else {
                    snprintf(alert_msg, sizeof(alert_msg),
                             "ALERT (1 event): Status=%s, Gas=%.1f ppm",
                             prv_level_to_rmaker_str(snap.muc_canh_bao), snap.ppm);
                }

                if (esp_rmaker_raise_alert(alert_msg) == ESP_OK) {
                    ESP_LOGW(TAG, "Push Alert sent: %s", alert_msg);
                    has_alerted = true;
                    last_alert_tick = now;
                    last_alert_level = snap.muc_canh_bao;
                }
            }
        } else if (pending_alerts > 1U) {
            char alert_msg[ESP_RMAKER_MAX_ALERT_LEN];
            snprintf(alert_msg, sizeof(alert_msg),
                     "ALERT (%lu events): Status=%s, Gas=%.1f ppm",
                     (unsigned long)pending_alerts,
                     prv_level_to_rmaker_str(snap.muc_canh_bao),
                     snap.ppm);

            if (esp_rmaker_raise_alert(alert_msg) == ESP_OK) {
                ESP_LOGW(TAG, "Aggregated Push Alert sent: %s", alert_msg);
                has_alerted = true;
                last_alert_tick = now;
                last_alert_level = snap.muc_canh_bao;
            }
        }

        if (snap.muc_canh_bao == MUC_AN_TOAN) {
            last_alert_level = MUC_AN_TOAN;
        }
    }
}

esp_err_t rainmaker_app_start(const rainmaker_app_ctx_t *ctx)
{
    ESP_RETURN_ON_FALSE(ctx != NULL && ctx->system_state != NULL &&
                        ctx->state_mutex != NULL && ctx->alert_sem != NULL &&
                        ctx->alarm_event_group != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid RainMaker context");

    s_ctx = *ctx;

    /* 1. Initialize NVS Flash */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs_flash_erase failed");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs_flash_init failed");

    /* 2. Initialize Netif, Default Event Loop and Wi-Fi STA */
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "esp_netif_init failed");
    esp_err_t loop_err = esp_event_loop_create_default();
    if (loop_err != ESP_OK && loop_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_event_loop_create_default failed: %s", esp_err_to_name(loop_err));
        return loop_err;
    }

    esp_netif_create_default_wifi_sta();
    wifi_init_config_t wifi_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&wifi_cfg), TAG, "esp_wifi_init failed");

    /* 3. Register Wi-Fi / IP / Provisioning / RainMaker event handlers */
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &prv_event_handler, NULL),
                        TAG, "reg WIFI_EVENT failed");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &prv_event_handler, NULL),
                        TAG, "reg IP_EVENT failed");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(NETWORK_PROV_EVENT, ESP_EVENT_ANY_ID, &prv_event_handler, NULL),
                        TAG, "reg NETWORK_PROV_EVENT failed");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(RMAKER_EVENT, ESP_EVENT_ANY_ID, &prv_event_handler, NULL),
                        TAG, "reg RMAKER_EVENT failed");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(RMAKER_COMMON_EVENT, ESP_EVENT_ANY_ID, &prv_event_handler, NULL),
                        TAG, "reg RMAKER_COMMON_EVENT failed");

    /* 4. Initialize RainMaker Node BEFORE network_prov_mgr_init to register user mapping endpoints */
    esp_rmaker_config_t rainmaker_cfg = {
        .enable_time_sync = true,
    };
    esp_rmaker_node_t *node = esp_rmaker_node_init(&rainmaker_cfg, RMAKER_NODE_NAME, RMAKER_NODE_TYPE);
    ESP_RETURN_ON_FALSE(node != NULL, ESP_FAIL, TAG, "esp_rmaker_node_init failed");

    /* 5. Create Device "Fire & Gas Detector" and 7 Parameters */
    s_device = esp_rmaker_device_create(RMAKER_DEVICE_NAME, "esp.device.sensor", NULL);
    ESP_RETURN_ON_FALSE(s_device != NULL, ESP_ERR_NO_MEM, TAG, "esp_rmaker_device_create failed");
    ESP_RETURN_ON_ERROR(esp_rmaker_device_add_cb(s_device, prv_rmaker_write_cb, NULL),
                        TAG, "esp_rmaker_device_add_cb failed");

    s_param_status = esp_rmaker_param_create("Status", NULL, esp_rmaker_str("SAFE"), PROP_FLAG_READ);
    s_param_flame = esp_rmaker_param_create("Flame Detected", NULL, esp_rmaker_bool(false), PROP_FLAG_READ);
    s_param_gas_ppm = esp_rmaker_param_create("Gas Level (ppm)", NULL, esp_rmaker_float(0.0f), PROP_FLAG_READ);
    s_param_incidents = esp_rmaker_param_create("Incident Count", NULL, esp_rmaker_int(0), PROP_FLAG_READ);

    s_param_gas_threshold = esp_rmaker_param_create("Gas Threshold (ppm)", NULL,
                                                    esp_rmaker_float(RMAKER_GAS_THRESHOLD_DEF),
                                                    PROP_FLAG_READ | PROP_FLAG_WRITE | PROP_FLAG_PERSIST);
    esp_rmaker_param_add_ui_type(s_param_gas_threshold, ESP_RMAKER_UI_SLIDER);
    esp_rmaker_param_add_bounds(s_param_gas_threshold,
                                esp_rmaker_float(RMAKER_GAS_THRESHOLD_MIN),
                                esp_rmaker_float(RMAKER_GAS_THRESHOLD_MAX),
                                esp_rmaker_float(RMAKER_GAS_THRESHOLD_STEP));

    s_param_reset_events = esp_rmaker_param_create("Reset Events", NULL, esp_rmaker_bool(false),
                                                   PROP_FLAG_READ | PROP_FLAG_WRITE);
    esp_rmaker_param_add_ui_type(s_param_reset_events, ESP_RMAKER_UI_TRIGGER);

    s_param_disconnect_wifi = esp_rmaker_param_create("Disconnect WiFi", NULL, esp_rmaker_bool(false),
                                                      PROP_FLAG_READ | PROP_FLAG_WRITE);
    esp_rmaker_param_add_ui_type(s_param_disconnect_wifi, ESP_RMAKER_UI_TRIGGER);

    ESP_RETURN_ON_ERROR(esp_rmaker_device_add_param(s_device, s_param_status), TAG, "add Status failed");
    ESP_RETURN_ON_ERROR(esp_rmaker_device_assign_primary_param(s_device, s_param_status), TAG, "assign primary failed");
    ESP_RETURN_ON_ERROR(esp_rmaker_device_add_param(s_device, s_param_flame), TAG, "add Flame Detected failed");
    ESP_RETURN_ON_ERROR(esp_rmaker_device_add_param(s_device, s_param_gas_ppm), TAG, "add Gas Level failed");
    ESP_RETURN_ON_ERROR(esp_rmaker_device_add_param(s_device, s_param_incidents), TAG, "add Incident Count failed");
    ESP_RETURN_ON_ERROR(esp_rmaker_device_add_param(s_device, s_param_gas_threshold), TAG, "add Gas Threshold failed");
    ESP_RETURN_ON_ERROR(esp_rmaker_device_add_param(s_device, s_param_reset_events), TAG, "add Reset Events failed");
    ESP_RETURN_ON_ERROR(esp_rmaker_device_add_param(s_device, s_param_disconnect_wifi), TAG, "add Disconnect WiFi failed");

    esp_rmaker_param_val_t *persisted_thr = esp_rmaker_param_get_val(s_param_gas_threshold);
    if (persisted_thr != NULL && persisted_thr->type == RMAKER_VAL_TYPE_FLOAT) {
        prv_apply_gas_threshold(persisted_thr->val.f);
    }

    ESP_RETURN_ON_ERROR(esp_rmaker_node_add_device(node, s_device), TAG, "add device failed");

    esp_rmaker_timezone_service_enable();
    esp_rmaker_system_serv_config_t sys_cfg = {
        .flags = SYSTEM_SERV_FLAGS_ALL,
        .reboot_seconds = 2,
        .reset_seconds = 2,
        .reset_reboot_seconds = 2,
    };
    esp_rmaker_system_service_enable(&sys_cfg);

    ESP_RETURN_ON_ERROR(esp_rmaker_start(), TAG, "esp_rmaker_start failed");

    /* 6. Derive service_name (PROV_XXXXXX) & 8-hex PoP from STA MAC */
    uint8_t mac[6] = {0};
    ESP_RETURN_ON_ERROR(esp_read_mac(mac, ESP_MAC_WIFI_STA), TAG, "esp_read_mac failed");
    snprintf(s_prov_name, sizeof(s_prov_name), "PROV_%02X%02X%02X", mac[3], mac[4], mac[5]);
#if RMAKER_USE_FIXED_POP
    snprintf(s_prov_pop, sizeof(s_prov_pop), "%s", RMAKER_POP_FIXED);
#else
    snprintf(s_prov_pop, sizeof(s_prov_pop), "%02X%02X%02X%02X", mac[2], mac[3], mac[4], mac[5]);
#endif

    /* 7. Initialize BLE Provisioning Manager and check Wi-Fi provisioning status */
    network_prov_mgr_config_t prov_cfg = {
        .scheme = network_prov_scheme_ble,
        .scheme_event_handler = NETWORK_PROV_SCHEME_BLE_EVENT_HANDLER_FREE_BLE,
        .app_event_handler = NETWORK_PROV_EVENT_HANDLER_NONE,
    };
    ESP_RETURN_ON_ERROR(network_prov_mgr_init(prov_cfg), TAG, "network_prov_mgr_init failed");

    bool provisioned = false;
    ESP_RETURN_ON_ERROR(network_prov_mgr_is_wifi_provisioned(&provisioned),
                        TAG, "network_prov_mgr_is_wifi_provisioned failed");

    if (!provisioned) {
        ESP_LOGI(TAG, "Device not provisioned -> starting BLE Provisioning: %s | PoP: %s", s_prov_name, s_prov_pop);
        s_prov_running = true;
        prv_set_prov_state(true, true, s_prov_name, s_prov_pop);
        ESP_RETURN_ON_ERROR(
            network_prov_mgr_start_provisioning(NETWORK_PROV_SECURITY_1,
                                                (const void *)s_prov_pop,
                                                s_prov_name,
                                                NULL),
            TAG, "network_prov_mgr_start_provisioning failed"
        );
    } else {
        ESP_LOGI(TAG, "Wi-Fi credentials found in NVS -> connecting STA and releasing BLE memory");
        s_prov_running = false;
        prv_set_prov_state(false, false, s_prov_name, s_prov_pop);
        network_prov_mgr_deinit();
        ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "esp_wifi_set_mode failed");
        ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "esp_wifi_start failed");
    }

    /* 8. Create low-priority vTaskRainMaker (Priority 1, Stack 6144 bytes) */
    BaseType_t ok = xTaskCreate(vTaskRainMaker,
                                "RainMaker_Sync",
                                TASK_STACK_RMAKER,
                                NULL,
                                TASK_PRIO_RMAKER,
                                &s_rmaker_task_handle);
    ESP_RETURN_ON_FALSE(ok == pdPASS, ESP_ERR_NO_MEM, TAG, "create vTaskRainMaker failed");

    return ESP_OK;
}
