#include <stdio.h>
#include <string.h>

#include "config_control.h"
#include "led_ui_on_g29.h"
#include "g29_button_map.h"
#include "CONFIG.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "nvs_flash.h"
#include "nvs.h"

#include "esp_now_sender.h"
#include "simulated_ffb.h"

static const char *TAG = "DEV_CONFIG";

#define NVS_NAMESPACE_S3_CFG "s3_cfg_ns"
#define NVS_KEY_ACTIVE_CAR "car_id"
#define CONFIG_SAVE_DELAY_TICKS pdMS_TO_TICKS(60000)

static car_config_packet_t g_active_config;
static uint8_t s_active_car_id = 0;
static uint8_t s_edit_car_id = 0;
static car_config_packet_t s_profile_configs[CAR_MAX_COUNT];
static uint8_t s_profile_macs[CAR_MAX_COUNT][6];
static bool s_profile_dirty[CAR_MAX_COUNT];
static bool s_profile_mac_dirty[CAR_MAX_COUNT];
static bool s_active_car_dirty = false;

static bool s_dev_mode_active = false;
static TickType_t s_last_config_change_tick = 0;
static uint32_t s_last_buttons = 0;
static uint32_t s_combo_hold_ticks = 0;
static bool s_combo_latched = false;

extern volatile s3_logic_state_t current_system_state;
extern QueueHandle_t espnow_tx_queue;

static void get_car_cfg_key(uint8_t car_id, char *out_key) {
    snprintf(out_key, 16, "cfg_car_%u", (unsigned int)car_id);
}

static void get_car_mac_key(uint8_t car_id, char *out_key) {
    snprintf(out_key, 16, "mac_car_%u", (unsigned int)car_id);
}

static bool is_config_valid(const car_config_packet_t *cfg) {
    if (cfg == NULL) return false;
    if (cfg->st_epa_left < 20 || cfg->st_epa_left > 100) return false;
    if (cfg->st_epa_right < 20 || cfg->st_epa_right > 100) return false;
    if (cfg->st_curve > 2) return false;
    if (cfg->st_sub_trim < -50 || cfg->st_sub_trim > 50) return false;
    if (cfg->th_epa_forward < 20 || cfg->th_epa_forward > 100) return false;
    if (cfg->th_epa_backward < 20 || cfg->th_epa_backward > 100) return false;
    if (cfg->th_curve > 2) return false;
    if (cfg->th_sub_trim < -50 || cfg->th_sub_trim > 50) return false;
    return cfg->st_gyro_gain >= 0 && cfg->st_gyro_gain <= 100;
}

static bool is_zero_mac(const uint8_t mac[6]) {
    static const uint8_t zero_mac[6] = {0};
    return memcmp(mac, zero_mac, sizeof(zero_mac)) == 0;
}

static bool is_valid_unicast_mac(const uint8_t mac[6]) {
    return mac != NULL && !is_zero_mac(mac) && (mac[0] & 0x01) == 0;
}

static void set_default_config(car_config_packet_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->packet_type = PKT_TYPE_CONFIG;
    cfg->st_gyro_gain = 50;
    cfg->st_epa_left = 100;
    cfg->st_epa_right = 100;
    cfg->th_epa_forward = 100;
    cfg->th_epa_backward = 100;
}

static bool has_pending_changes(void) {
    if (s_active_car_dirty) return true;
    for (uint8_t i = 0; i < CAR_MAX_COUNT; i++) {
        if (s_profile_dirty[i] || s_profile_mac_dirty[i]) return true;
    }
    return false;
}

static bool has_active_config_changes(void) {
    return s_active_car_dirty || s_profile_dirty[s_active_car_id];
}

static void note_change(void) {
    s_last_config_change_tick = xTaskGetTickCount();
}

static esp_err_t write_blob_if_changed(
    nvs_handle_t handle,
    const char *key,
    const void *value,
    size_t value_size,
    bool *changed)
{
    uint8_t existing[sizeof(car_config_packet_t)];
    size_t existing_size = sizeof(existing);
    esp_err_t err = nvs_get_blob(handle, key, existing, &existing_size);
    if (err == ESP_OK && existing_size == value_size &&
        memcmp(existing, value, value_size) == 0) {
        return ESP_OK;
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND && err != ESP_ERR_NVS_INVALID_LENGTH) {
        return err;
    }

    err = nvs_set_blob(handle, key, value, value_size);
    if (err == ESP_OK) *changed = true;
    return err;
}

bool config_control_save_to_nvs(void) {
    if (!has_pending_changes()) return true;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE_S3_CFG, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open S3 NVS: %s", esp_err_to_name(err));
        return false;
    }

    bool changed = false;
    if (s_active_car_dirty) {
        uint8_t existing_car_id = 0;
        err = nvs_get_u8(handle, NVS_KEY_ACTIVE_CAR, &existing_car_id);
        if (err == ESP_OK && existing_car_id == s_active_car_id) {
            err = ESP_OK;
        } else if (err == ESP_ERR_NVS_NOT_FOUND || err == ESP_OK) {
            err = nvs_set_u8(handle, NVS_KEY_ACTIVE_CAR, s_active_car_id);
            if (err == ESP_OK) changed = true;
        }
        if (err != ESP_OK) goto save_failed;
    }

    for (uint8_t i = 0; i < CAR_MAX_COUNT; i++) {
        char key[16];
        if (s_profile_dirty[i]) {
            get_car_cfg_key(i, key);
            err = write_blob_if_changed(
                handle, key, &s_profile_configs[i], sizeof(car_config_packet_t), &changed);
            if (err != ESP_OK) goto save_failed;
        }
        if (s_profile_mac_dirty[i]) {
            get_car_mac_key(i, key);
            err = write_blob_if_changed(handle, key, s_profile_macs[i], 6, &changed);
            if (err != ESP_OK) goto save_failed;
        }
    }

    if (changed) {
        err = nvs_commit(handle);
        if (err != ESP_OK) goto save_failed;
    }
    nvs_close(handle);

    s_active_car_dirty = false;
    memset(s_profile_dirty, 0, sizeof(s_profile_dirty));
    memset(s_profile_mac_dirty, 0, sizeof(s_profile_mac_dirty));
    ESP_LOGI(TAG, "S3 NVS: pending profile changes saved%s.",
             changed ? "" : " (identical values; flash write skipped)");
    return true;

save_failed:
    ESP_LOGE(TAG, "S3 NVS save failed: %s", esp_err_to_name(err));
    nvs_close(handle);
    return false;
}

bool config_control_load_from_nvs(void) {
    memcpy(s_profile_macs, CAR_MAC_TABLE, sizeof(s_profile_macs));
    memset(s_profile_dirty, 0, sizeof(s_profile_dirty));
    memset(s_profile_mac_dirty, 0, sizeof(s_profile_mac_dirty));
    s_active_car_id = 0;
    s_edit_car_id = 0;
    bool active_config_loaded = false;

    for (uint8_t i = 0; i < CAR_MAX_COUNT; i++) {
        set_default_config(&s_profile_configs[i]);
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE_S3_CFG, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        uint8_t saved_car_id = 0;
        if (nvs_get_u8(handle, NVS_KEY_ACTIVE_CAR, &saved_car_id) == ESP_OK &&
            saved_car_id < CAR_MAX_COUNT) {
            s_active_car_id = saved_car_id;
            s_edit_car_id = saved_car_id;
        }

        for (uint8_t i = 0; i < CAR_MAX_COUNT; i++) {
            char key[16];
            car_config_packet_t loaded_config;
            size_t config_size = sizeof(loaded_config);
            get_car_cfg_key(i, key);
            err = nvs_get_blob(handle, key, &loaded_config, &config_size);
            if (err == ESP_OK && config_size == sizeof(loaded_config) &&
                is_config_valid(&loaded_config)) {
                loaded_config.packet_type = PKT_TYPE_CONFIG;
                s_profile_configs[i] = loaded_config;
                if (i == s_active_car_id) active_config_loaded = true;
            }

            uint8_t loaded_mac[6];
            size_t mac_size = sizeof(loaded_mac);
            get_car_mac_key(i, key);
            err = nvs_get_blob(handle, key, loaded_mac, &mac_size);
            if (err == ESP_OK && mac_size == sizeof(loaded_mac) &&
                (is_zero_mac(loaded_mac) || is_valid_unicast_mac(loaded_mac))) {
                memcpy(s_profile_macs[i], loaded_mac, sizeof(loaded_mac));
            }
        }
        nvs_close(handle);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "Failed to open S3 NVS for loading: %s", esp_err_to_name(err));
    }

    g_active_config = s_profile_configs[s_active_car_id];
    if (!esp_now_sender_set_active_car(s_active_car_id, s_profile_macs[s_active_car_id])) {
        ESP_LOGE(TAG, "Active vehicle %u has no valid configured MAC address.", s_active_car_id + 1);
    }
    return active_config_loaded;
}

bool config_control_select_car(uint8_t car_id) {
    if (car_id >= CAR_MAX_COUNT || !is_valid_unicast_mac(s_profile_macs[car_id])) {
        ESP_LOGE(TAG, "Cannot activate vehicle %u: its MAC is missing or invalid.", car_id + 1);
        return false;
    }
    if (!esp_now_sender_set_active_car(car_id, s_profile_macs[car_id])) {
        ESP_LOGE(TAG, "ESP-NOW could not select vehicle %u.", car_id + 1);
        return false;
    }

    if (car_id != s_active_car_id) {
        s_active_car_id = car_id;
        s_active_car_dirty = true;
        g_active_config = s_profile_configs[car_id];
        note_change();
        simulated_ffb_reset();
        ESP_LOGW(TAG, ">>> ACTIVE VEHICLE SWITCHED -> [VEHICLE %d] <<<", car_id + 1);
    }
    s_edit_car_id = car_id;
    return true;
}

uint8_t config_control_get_active_car_id(void) {
    return s_active_car_id;
}

uint8_t config_control_get_edit_car_id(void) {
    return s_edit_car_id;
}

esp_err_t config_control_get_profile(
    uint8_t car_id,
    car_config_packet_t *out_config,
    uint8_t out_mac[6])
{
    if (car_id >= CAR_MAX_COUNT || out_config == NULL || out_mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_config = (car_id == s_active_car_id) ? g_active_config : s_profile_configs[car_id];
    memcpy(out_mac, s_profile_macs[car_id], 6);
    return ESP_OK;
}

esp_err_t config_control_select_edit_car(uint8_t car_id) {
    if (!s_dev_mode_active) return ESP_ERR_INVALID_STATE;
    if (car_id >= CAR_MAX_COUNT) return ESP_ERR_INVALID_ARG;
    s_edit_car_id = car_id;
    return ESP_OK;
}

esp_err_t config_control_update_profile_config(
    uint8_t car_id,
    const car_config_packet_t *new_config,
    bool *active_config_changed,
    car_config_packet_t *out_active_config)
{
    if (!s_dev_mode_active) return ESP_ERR_INVALID_STATE;
    if (car_id >= CAR_MAX_COUNT || new_config == NULL ||
        active_config_changed == NULL || out_active_config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (car_id != s_edit_car_id || !is_config_valid(new_config)) {
        return ESP_ERR_INVALID_ARG;
    }

    car_config_packet_t updated_config = *new_config;
    updated_config.packet_type = PKT_TYPE_CONFIG;
    *active_config_changed = false;
    *out_active_config = g_active_config;

    if (memcmp(&s_profile_configs[car_id], &updated_config, sizeof(updated_config)) == 0) {
        return ESP_OK;
    }

    s_profile_configs[car_id] = updated_config;
    s_profile_dirty[car_id] = true;
    if (car_id == s_active_car_id) {
        g_active_config = updated_config;
        *out_active_config = updated_config;
        *active_config_changed = true;
    }
    note_change();
    return ESP_OK;
}

esp_err_t config_control_update_profile_mac(uint8_t car_id, const uint8_t mac[6]) {
    if (!s_dev_mode_active) return ESP_ERR_INVALID_STATE;
    if (car_id >= CAR_MAX_COUNT || mac == NULL || car_id != s_edit_car_id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!is_valid_unicast_mac(mac)) return ESP_ERR_INVALID_ARG;
    if (memcmp(s_profile_macs[car_id], mac, 6) == 0) return ESP_OK;

    memcpy(s_profile_macs[car_id], mac, 6);
    s_profile_mac_dirty[car_id] = true;
    note_change();
    return ESP_OK;
}

esp_err_t config_control_activate_car(uint8_t car_id) {
    if (!s_dev_mode_active) return ESP_ERR_INVALID_STATE;
    if (car_id >= CAR_MAX_COUNT || !is_valid_unicast_mac(s_profile_macs[car_id])) {
        return ESP_ERR_INVALID_ARG;
    }
    return config_control_select_car(car_id) ? ESP_OK : ESP_FAIL;
}

void config_control_init(void) {
    memcpy(s_profile_macs, CAR_MAC_TABLE, sizeof(s_profile_macs));
    for (uint8_t i = 0; i < CAR_MAX_COUNT; i++) {
        set_default_config(&s_profile_configs[i]);
    }
    g_active_config = s_profile_configs[0];

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        err = nvs_flash_erase();
        if (err == ESP_OK) err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS initialization failed: %s", esp_err_to_name(err));
        if (!esp_now_sender_set_active_car(0, s_profile_macs[0])) {
            ESP_LOGE(TAG, "Could not set the default ESP-NOW target.");
        }
        return;
    }

    if (config_control_load_from_nvs()) {
        ESP_LOGI(TAG, "S3 NVS: vehicle %u settings loaded.", s_active_car_id + 1);
    } else {
        s_profile_dirty[s_active_car_id] = true;
        s_active_car_dirty = true;
        note_change();
        if (!config_control_save_to_nvs()) {
            ESP_LOGE(TAG, "Failed to save the initial default profile.");
        }
        ESP_LOGI(TAG, "Config Manager initialized with default vehicle 1 settings.");
    }

    s_dev_mode_active = false;
    s_combo_hold_ticks = 0;
    s_combo_latched = false;
}

bool config_control_is_dev_mode(void) {
    return s_dev_mode_active;
}

void config_control_set_dev_mode(bool enable) {
    if (s_dev_mode_active == enable) return;

    s_dev_mode_active = enable;
    if (enable) {
        current_system_state = STATE_DEV_MODE;
        ESP_LOGW(TAG, ">>> DEV MODE ACTIVATED! Phone configuration is available. <<<");
        g29_led_ui_reset_throttle_cache();
        g29_led_ui_intro_animation();
        return;
    }

    current_system_state = STATE_SYS_ACTIVE;
    ESP_LOGW(TAG, ">>> DEV MODE DEACTIVATED! Normal driving active <<<");
    if (has_pending_changes()) {
        bool active_config_changed = has_active_config_changes();
        if (!config_control_save_to_nvs()) {
            note_change();
        }
        if (active_config_changed && espnow_tx_queue != NULL) {
            espnow_tx_item_t cmd_item;
            memset(&cmd_item, 0, sizeof(cmd_item));
            cmd_item.length = sizeof(car_command_packet_t);
            cmd_item.payload.command.packet_type = PKT_TYPE_COMMAND;
            cmd_item.payload.command.command_id = CMD_CONFIG_SAVE;
            if (xQueueSend(espnow_tx_queue, &cmd_item, 0) != pdTRUE) {
                ESP_LOGE(TAG, "Could not enqueue CMD_CONFIG_SAVE.");
            }
        }
    }
    g29_led_ui_exit_animation();
    g29_led_ui_clear();
    g29_led_ui_reset_throttle_cache();
}

void config_control_poll(void) {
    if (!has_pending_changes()) return;
    if ((xTaskGetTickCount() - s_last_config_change_tick) < CONFIG_SAVE_DELAY_TICKS) return;

    bool active_config_changed = has_active_config_changes();
    if (!config_control_save_to_nvs()) {
        note_change();
        return;
    }
    if (active_config_changed && espnow_tx_queue != NULL) {
        espnow_tx_item_t cmd_item;
        memset(&cmd_item, 0, sizeof(cmd_item));
        cmd_item.length = sizeof(car_command_packet_t);
        cmd_item.payload.command.packet_type = PKT_TYPE_COMMAND;
        cmd_item.payload.command.command_id = CMD_CONFIG_SAVE;
        if (xQueueSend(espnow_tx_queue, &cmd_item, 0) != pdTRUE) {
            ESP_LOGE(TAG, "Could not enqueue delayed CMD_CONFIG_SAVE.");
        }
    }
}

const car_config_packet_t *config_control_get_active_config(void) {
    return &g_active_config;
}

void config_control_process(const g29_telemetry_t *telemetry) {
    if (telemetry == NULL) return;

    uint32_t current_buttons = telemetry->buttons_state;
    uint32_t pressed = current_buttons & ~s_last_buttons;
    s_last_buttons = current_buttons;

    bool combo_held =
        ((current_buttons & (BTN_SHARE | BTN_OPTIONS)) == (BTN_SHARE | BTN_OPTIONS)) ||
        ((current_buttons & BTN_PS) != 0);
    if (combo_held) {
        if (!s_combo_latched && ++s_combo_hold_ticks >= 75) {
            config_control_set_dev_mode(!s_dev_mode_active);
            s_combo_latched = true;
        }
    } else {
        s_combo_hold_ticks = 0;
        s_combo_latched = false;
    }

    if (s_dev_mode_active) return;

    if (pressed & BTN_R3) {
        bool ffb_active = simulated_ffb_toggle();
        if (ffb_active) {
            ESP_LOGW(TAG, ">>> SIMULATED FFB ENABLED! <<<");
            g29_led_ui_set_raw(0x03);
        } else {
            ESP_LOGW(TAG, ">>> SIMULATED FFB DISABLED (WHEEL FREE)! <<<");
            g29_led_ui_set_raw(0x10);
        }
        vTaskDelay(pdMS_TO_TICKS(180));
        g29_led_ui_clear();
        g29_led_ui_reset_throttle_cache();
    }

    if (current_buttons & BTN_ENTER) {
        bool next = (pressed & (BTN_DIAL_RIGHT | BTN_PLUS | BTN_DPAD_RIGHT | BTN_PADDLE_RIGHT)) != 0;
        bool previous = (pressed & (BTN_DIAL_LEFT | BTN_MINUS | BTN_DPAD_LEFT | BTN_PADDLE_LEFT)) != 0;
        if (next) {
            config_control_select_car((s_active_car_id + 1) % CAR_MAX_COUNT);
        } else if (previous) {
            config_control_select_car((s_active_car_id + CAR_MAX_COUNT - 1) % CAR_MAX_COUNT);
        }
    }
}
