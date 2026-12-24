#include <string.h>
#include "esp_event.h"
#include "esp_wifi.h"
#include "esp_now.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"

#include "g29_config.h"
#include "CONFIG.h"
#include "esp_now_sender.h"

static const char *TAG = "ESP_NOW_SENDER";

uint8_t target_car_mac[6];
static uint8_t s_active_car_id = ACTIVE_CAR_ID;
static bool s_esp_now_is_initialized = false;

static volatile bool s_car_connected = false;
static volatile bool s_car_reconnected = false;
static volatile uint32_t s_consecutive_tx_fails = 0;
static bool s_target_mac_valid = false;
static portMUX_TYPE s_target_mac_mux = portMUX_INITIALIZER_UNLOCKED;

extern QueueHandle_t espnow_tx_queue;
static TaskHandle_t espnow_tx_task_handle = NULL;

// ESP-NOW Send Status Callback (ACK Tracking)
static void on_esp_now_send_cb(const esp_now_send_info_t *tx_info, esp_now_send_status_t status) {
    if (status == ESP_NOW_SEND_SUCCESS) {
        s_consecutive_tx_fails = 0;
        if (!s_car_connected) {
            s_car_connected = true;
            s_car_reconnected = true; // Vehicle powered on or entered RF range
            ESP_LOGI(TAG, ">>> VEHICLE RF LINK ACTIVE (Online)! <<<");
        }
    } else {
        s_consecutive_tx_fails++;
        if (s_consecutive_tx_fails >= 25 && s_car_connected) { // ~500ms of non-responsiveness
            s_car_connected = false;
            ESP_LOGW(TAG, ">>> VEHICLE DISCONNECTED / OFFLINE <<<");
        }
    }
}

// ESP-NOW Sender Task (Reads directly from queue)
static void esp_now_sender_task(void *arg) {
    espnow_tx_item_t item;
    
    while (1) {
        // Block indefinitely until item is queued (0% idle CPU)
        if (xQueueReceive(espnow_tx_queue, &item, portMAX_DELAY) == pdTRUE) {
            uint8_t destination[6];
            portENTER_CRITICAL(&s_target_mac_mux);
            bool target_is_valid = s_target_mac_valid;
            memcpy(destination, target_car_mac, sizeof(destination));
            portEXIT_CRITICAL(&s_target_mac_mux);
            if (target_is_valid) {
                esp_now_send(destination, (uint8_t *)&item.payload, item.length);
            }
        }
    }
}

void init_esp_now_sender(void) {
    // NVS Flash Initialization
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // 1. Wi-Fi and ESP-NOW Setup
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t event_loop_err = esp_event_loop_create_default();
    if (event_loop_err != ESP_OK && event_loop_err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(event_loop_err);
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));                   // Disable power save for minimum latency
    ESP_ERROR_CHECK(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE));   // Fixed Channel 1

    ESP_ERROR_CHECK(esp_now_init());
    s_esp_now_is_initialized = true;

    ESP_ERROR_CHECK(esp_now_register_send_cb(on_esp_now_send_cb));

    // 2. Peer (Target Vehicle) Registration
    uint8_t active_mac[6];
    uint8_t active_car_id;
    portENTER_CRITICAL(&s_target_mac_mux);
    bool target_is_valid = s_target_mac_valid;
    memcpy(active_mac, target_car_mac, sizeof(active_mac));
    active_car_id = s_active_car_id;
    portEXIT_CRITICAL(&s_target_mac_mux);
    bool is_valid = target_is_valid && (active_mac[0] & 0x01) == 0;
    if (is_valid) {
        esp_now_peer_info_t peerInfo = {};
        memcpy(peerInfo.peer_addr, active_mac, 6);
        peerInfo.channel = 1;
        peerInfo.encrypt = false;
        esp_err_t err = esp_now_add_peer(&peerInfo);
        if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
            ESP_LOGE(TAG, "Failed to add active vehicle peer: %s", esp_err_to_name(err));
            portENTER_CRITICAL(&s_target_mac_mux);
            s_target_mac_valid = false;
            portEXIT_CRITICAL(&s_target_mac_mux);
        }
        ESP_LOGI(TAG, "Active Vehicle ID: %d | Target MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                 active_car_id + 1,
                 active_mac[0], active_mac[1], active_mac[2],
                 active_mac[3], active_mac[4], active_mac[5]);
    } else {
        ESP_LOGW(TAG, "Active Vehicle ID: %d MAC address is unconfigured (00:00:00:00:00:00)!", active_car_id + 1);
    }

    // Spawn transmission task
    xTaskCreatePinnedToCore(
        esp_now_sender_task,   
        "esp_now_sender",      
        4096,                  
        NULL,                  
        4,                     
        &espnow_tx_task_handle,
        OTHER_TASK_CORE        
    );
}

bool esp_now_sender_set_active_car(uint8_t car_id, const uint8_t mac[6]) {
    static const uint8_t zero_mac[6] = {0};
    if (car_id >= CAR_MAX_COUNT || mac == NULL ||
        memcmp(mac, zero_mac, sizeof(zero_mac)) == 0 || (mac[0] & 0x01) != 0) {
        return false;
    }

    uint8_t previous_mac[6];
    portENTER_CRITICAL(&s_target_mac_mux);
    memcpy(previous_mac, target_car_mac, sizeof(previous_mac));
    bool previous_mac_valid = s_target_mac_valid;
    portEXIT_CRITICAL(&s_target_mac_mux);
    bool same_mac = memcmp(previous_mac, mac, sizeof(previous_mac)) == 0;

    if (s_esp_now_is_initialized && !esp_now_is_peer_exist(mac)) {
        esp_now_peer_info_t peer_info = {};
        memcpy(peer_info.peer_addr, mac, sizeof(peer_info.peer_addr));
        peer_info.channel = 1;
        peer_info.encrypt = false;
        esp_err_t err = esp_now_add_peer(&peer_info);
        if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
            ESP_LOGE(TAG, "Failed to add vehicle %u peer: %s", car_id + 1, esp_err_to_name(err));
            return false;
        }
    }

    if (s_esp_now_is_initialized && !same_mac && previous_mac_valid &&
        esp_now_is_peer_exist(previous_mac)) {
        esp_err_t err = esp_now_del_peer(previous_mac);
        if (err != ESP_OK && err != ESP_ERR_ESPNOW_NOT_FOUND) {
            ESP_LOGE(TAG, "Failed to remove previous ESP-NOW peer: %s", esp_err_to_name(err));
        }
    }

    portENTER_CRITICAL(&s_target_mac_mux);
    s_active_car_id = car_id;
    memcpy(target_car_mac, mac, sizeof(target_car_mac));
    s_target_mac_valid = true;
    portEXIT_CRITICAL(&s_target_mac_mux);
    s_car_connected = false;
    if (s_esp_now_is_initialized) s_car_reconnected = true;

    ESP_LOGI(TAG, "Active target -> vehicle %u | MAC %02X:%02X:%02X:%02X:%02X:%02X",
             car_id + 1, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return true;
}

uint8_t esp_now_sender_get_active_car(void) {
    portENTER_CRITICAL(&s_target_mac_mux);
    uint8_t car_id = s_active_car_id;
    portEXIT_CRITICAL(&s_target_mac_mux);
    return car_id;
}

void esp_now_sender_get_active_car_mac(uint8_t out_mac[6]) {
    if (out_mac == NULL) return;
    portENTER_CRITICAL(&s_target_mac_mux);
    memcpy(out_mac, target_car_mac, sizeof(target_car_mac));
    portEXIT_CRITICAL(&s_target_mac_mux);
}

bool esp_now_sender_is_car_connected(void) {
    return s_car_connected;
}

bool esp_now_sender_check_and_clear_reconnected(void) {
    if (s_car_reconnected) {
        s_car_reconnected = false;
        return true;
    }
    return false;
}
