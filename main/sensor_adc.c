#include "sensor_adc.h"
#include <math.h>
#include "esp_check.h"
#include "esp_log.h"
#include "app_config.h"

static const char *TAG = "SENSOR_ADC";

static adc_oneshot_unit_handle_t s_adc_handle = NULL;

esp_err_t sensor_adc_init(void)
{
    adc_oneshot_unit_init_cfg_t init_cfg = {
        .unit_id = ADC_UNIT_SENSORS,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&init_cfg, &s_adc_handle), TAG, "new ADC unit failed");

    adc_oneshot_chan_cfg_t mq9_cfg = {
        .bitwidth = ADC_BITWIDTH_SENSORS,
        .atten = MQ9_ADC_ATTEN,
    };
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc_handle, ADC_CH_MQ9, &mq9_cfg),
                        TAG, "config MQ-9 channel failed");

    ESP_LOGI(TAG, "Khoi tao ADC_UNIT_1 thanh cong cho MQ-9 (ch=%d)", (int)ADC_CH_MQ9);
    return ESP_OK;
}

float TinhNongDoKhi(int raw_data)
{
    if (raw_data <= 0) {
        return 0.0f;
    }
    if (raw_data >= 4090) {
        return 2000.0f;
    }

    float v_data = (raw_data / ADC_LEVEL) * V_REF;
    float Rs = 10.0f * ((V_REF / v_data) - 1.0f);
    float ty_le_Rs_Ro = Rs / MQ_RO;
    return 599.65f * powf(ty_le_Rs_Ro, -2.244f);
}

esp_err_t sensor_adc_read_mq9(float *out_ppm, int *out_raw)
{
    if (s_adc_handle == NULL || out_ppm == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    int raw = 0;
    ESP_RETURN_ON_ERROR(adc_oneshot_read(s_adc_handle, ADC_CH_MQ9, &raw), TAG, "read MQ-9 failed");

    if (out_raw != NULL) {
        *out_raw = raw;
    }
    *out_ppm = TinhNongDoKhi(raw);
    return ESP_OK;
}
