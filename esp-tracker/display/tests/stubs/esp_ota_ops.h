#pragma once
#include <stdint.h>
typedef int esp_err_t_ota;
typedef enum { ESP_OTA_IMG_NEW, ESP_OTA_IMG_PENDING_VERIFY, ESP_OTA_IMG_VALID, ESP_OTA_IMG_INVALID } esp_ota_img_states_t;
typedef struct esp_partition_t esp_partition_t;
const esp_partition_t *esp_ota_get_running_partition(void);
int esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *st);
int esp_ota_mark_app_valid_cancel_rollback(void);
#ifndef ESP_OK
#define ESP_OK 0
#endif
