#ifndef CONFIG_CONTROL_H
#define CONFIG_CONTROL_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "g29_config.h"

/**
 * @brief Initializes the config controller, loading persistent settings from NVS.
 */
void config_control_init(void);

/**
 * @brief Selects the active vehicle and applies its cached profile.
 * @param car_id Vehicle index between 0 and 4
 * @return true if successful
 */
bool config_control_select_car(uint8_t car_id);

/**
 * @brief Returns current active vehicle index (0-4).
 */
uint8_t config_control_get_active_car_id(void);

uint8_t config_control_get_edit_car_id(void);
esp_err_t config_control_get_profile(uint8_t car_id, car_config_packet_t *out_config, uint8_t out_mac[6]);
esp_err_t config_control_select_edit_car(uint8_t car_id);
esp_err_t config_control_update_profile_config(
    uint8_t car_id,
    const car_config_packet_t *new_config,
    bool *active_config_changed,
    car_config_packet_t *out_active_config);
esp_err_t config_control_update_profile_mac(uint8_t car_id, const uint8_t mac[6]);
esp_err_t config_control_activate_car(uint8_t car_id);
void config_control_poll(void);

/**
 * @brief Checks if Dev Mode is currently active.
 */
bool config_control_is_dev_mode(void);

/**
 * @brief Overrides Dev Mode state.
 */
void config_control_set_dev_mode(bool enable);

/**
 * @brief Processes Dev Mode toggle and normal-mode G29 shortcuts.
 * @param telemetry Real-time G29 telemetry
 */
void config_control_process(const g29_telemetry_t *telemetry);

/**
 * @brief Returns pointer to current active configuration.
 */
const car_config_packet_t* config_control_get_active_config(void);

/**
 * @brief Persists all pending profile, MAC, and active-vehicle changes to NVS.
 */
bool config_control_save_to_nvs(void);

/**
 * @brief Loads stored configuration from S3 NVS.
 */
bool config_control_load_from_nvs(void);

#endif // CONFIG_CONTROL_H
