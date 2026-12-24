#ifndef PHONE_CONFIG_SERVER_H
#define PHONE_CONFIG_SERVER_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "CONFIG.h"
#include "g29_config.h"

typedef enum {
    PHONE_CONFIG_REQUEST_GET_STATE,
    PHONE_CONFIG_REQUEST_SELECT_PROFILE,
    PHONE_CONFIG_REQUEST_UPDATE_CONFIG,
    PHONE_CONFIG_REQUEST_UPDATE_MAC,
    PHONE_CONFIG_REQUEST_ACTIVATE_PROFILE
} phone_config_request_type_t;

typedef struct {
    uint32_t request_id;
    phone_config_request_type_t type;
    uint8_t profile_id;
    car_config_packet_t config;
    uint8_t mac[6];
} phone_config_request_t;

typedef struct {
    uint32_t request_id;
    esp_err_t status;
    bool dev_mode_active;
    uint8_t active_profile_id;
    uint8_t editing_profile_id;
    uint8_t radio_target_id;
    uint8_t radio_target_mac[6];
    car_config_packet_t profiles[CAR_MAX_COUNT];
    uint8_t profile_macs[CAR_MAX_COUNT][6];
} phone_config_response_t;

esp_err_t phone_config_server_start(QueueHandle_t request_queue, QueueHandle_t response_queue);
esp_err_t phone_config_server_stop(void);

#endif
