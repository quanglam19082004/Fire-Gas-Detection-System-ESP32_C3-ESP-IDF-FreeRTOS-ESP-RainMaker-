#ifndef SENSOR_ADC_H
#define SENSOR_ADC_H

#include "esp_err.h"

/**
 * @brief Khoi tao ADC_UNIT_1 va kenh ADC cho cam bien khi MQ-9.
 */
esp_err_t sensor_adc_init(void);

/**
 * @brief Quy doi gia tri raw ADC cua cam bien khi MQ-9 sang nong do ppm.
 */
float TinhNongDoKhi(int raw_data);

/**
 * @brief Doc cam bien khi MQ-9.
 */
esp_err_t sensor_adc_read_mq9(float *out_ppm, int *out_raw);

#endif /* SENSOR_ADC_H */
