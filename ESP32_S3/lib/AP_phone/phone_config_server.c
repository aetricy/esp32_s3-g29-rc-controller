#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "cJSON.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/task.h"

#if defined(__has_include)
#if __has_include("ap_credentials.h")
#include "ap_credentials.h"
#else
#include "ap_credentials.h.example"
#endif
#else
#include "ap_credentials.h.example"
#endif
#include "phone_config_server.h"

static const char *TAG = "PHONE_CONFIG";
#define PHONE_CONFIG_MAX_BODY 1024
#define PHONE_CONFIG_WAIT_TICKS pdMS_TO_TICKS(3000)

extern const uint8_t phone_config_html[];
extern const size_t phone_config_html_size;

typedef struct {
    const char *uri;
    httpd_method_t method;
    phone_config_request_type_t request_type;
} phone_route_t;

static phone_route_t s_routes[] = {
    {"/api/state", HTTP_GET, PHONE_CONFIG_REQUEST_GET_STATE},
    {"/api/profile", HTTP_POST, PHONE_CONFIG_REQUEST_SELECT_PROFILE},
    {"/api/config", HTTP_POST, PHONE_CONFIG_REQUEST_UPDATE_CONFIG},
    {"/api/mac", HTTP_POST, PHONE_CONFIG_REQUEST_UPDATE_MAC},
    {"/api/activate", HTTP_POST, PHONE_CONFIG_REQUEST_ACTIVATE_PROFILE}
};

static QueueHandle_t s_request_queue;
static QueueHandle_t s_response_queue;
static httpd_handle_t s_http_server;
static esp_netif_t *s_ap_netif;
static bool s_event_loop_ready;
static volatile bool s_stopping = true;
static uint32_t s_next_request_id;

static void set_status_for_error(httpd_req_t *request, esp_err_t err) {
    if (err == ESP_ERR_INVALID_ARG) {
        httpd_resp_set_status(request, "400 Bad Request");
    } else if (err == ESP_ERR_INVALID_STATE) {
        httpd_resp_set_status(request, "409 Conflict");
    } else if (err == ESP_ERR_TIMEOUT) {
        httpd_resp_set_status(request, "504 Gateway Timeout");
    } else {
        httpd_resp_set_status(request, "500 Internal Server Error");
    }
}

static esp_err_t send_error(httpd_req_t *request, esp_err_t err, const char *message) {
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return ESP_ERR_NO_MEM;
    cJSON_AddStringToObject(root, "error", message);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) return ESP_ERR_NO_MEM;

    set_status_for_error(request, err);
    httpd_resp_set_type(request, "application/json");
    esp_err_t result = httpd_resp_send(request, json, HTTPD_RESP_USE_STRLEN);
    cJSON_free(json);
    return result;
}

static cJSON *read_json_body(httpd_req_t *request, esp_err_t *error) {
    if (request->content_len == 0 || request->content_len >= PHONE_CONFIG_MAX_BODY) {
        *error = ESP_ERR_INVALID_ARG;
        return NULL;
    }

    char body[PHONE_CONFIG_MAX_BODY];
    size_t received = 0;
    while (received < request->content_len) {
        int count = httpd_req_recv(
            request, body + received, request->content_len - received);
        if (count <= 0) {
            *error = count == HTTPD_SOCK_ERR_TIMEOUT ? ESP_ERR_TIMEOUT : ESP_FAIL;
            return NULL;
        }
        received += (size_t)count;
    }
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (root == NULL) *error = ESP_ERR_INVALID_ARG;
    else *error = ESP_OK;
    return root;
}

static bool read_integer(const cJSON *object, const char *key, int min, int max, int *value) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(item) || item->valuedouble != item->valueint ||
        item->valueint < min || item->valueint > max) {
        return false;
    }
    *value = item->valueint;
    return true;
}

static bool read_boolean(const cJSON *object, const char *key, bool *value) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (cJSON_IsBool(item)) {
        *value = cJSON_IsTrue(item);
        return true;
    }
    return false;
}

static bool parse_profile_id(const cJSON *root, uint8_t *profile_id) {
    int value;
    if (!read_integer(root, "profile_id", 0, CAR_MAX_COUNT - 1, &value)) return false;
    *profile_id = (uint8_t)value;
    return true;
}

static bool parse_config(const cJSON *root, car_config_packet_t *config) {
    const cJSON *object = cJSON_GetObjectItemCaseSensitive(root, "config");
    if (!cJSON_IsObject(object)) return false;

    int value;
    bool flag;
    memset(config, 0, sizeof(*config));
    config->packet_type = PKT_TYPE_CONFIG;
    if (!read_integer(object, "st_epa_left", 20, 100, &value)) return false;
    config->st_epa_left = (uint8_t)value;
    if (!read_integer(object, "st_epa_right", 20, 100, &value)) return false;
    config->st_epa_right = (uint8_t)value;
    if (!read_integer(object, "st_curve", 0, 2, &value)) return false;
    config->st_curve = (uint8_t)value;
    if (!read_integer(object, "st_sub_trim", -50, 50, &value)) return false;
    config->st_sub_trim = (int8_t)value;
    if (!read_boolean(object, "st_reverse", &flag)) return false;
    config->st_reverse = flag;
    if (!read_integer(object, "th_epa_forward", 20, 100, &value)) return false;
    config->th_epa_forward = (uint8_t)value;
    if (!read_integer(object, "th_epa_backward", 20, 100, &value)) return false;
    config->th_epa_backward = (uint8_t)value;
    if (!read_integer(object, "th_curve", 0, 2, &value)) return false;
    config->th_curve = (uint8_t)value;
    if (!read_integer(object, "th_sub_trim", -50, 50, &value)) return false;
    config->th_sub_trim = (int8_t)value;
    if (!read_boolean(object, "th_reverse", &flag)) return false;
    config->th_reverse = flag;
    if (!read_integer(object, "st_gyro_gain", 0, 100, &value)) return false;
    config->st_gyro_gain = (int8_t)value;
    return true;
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_mac(const cJSON *root, uint8_t mac[6]) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "mac");
    if (!cJSON_IsString(item) || item->valuestring == NULL ||
        strlen(item->valuestring) != 17) {
        return false;
    }

    const char *text = item->valuestring;
    for (size_t i = 0; i < 6; i++) {
        int high = hex_value(text[i * 3]);
        int low = hex_value(text[i * 3 + 1]);
        if (high < 0 || low < 0 || (i < 5 && text[i * 3 + 2] != ':')) return false;
        mac[i] = (uint8_t)((high << 4) | low);
    }
    bool nonzero = false;
    for (size_t i = 0; i < 6; i++) nonzero |= mac[i] != 0;
    return nonzero && (mac[0] & 0x01) == 0;
}

static esp_err_t enqueue_and_wait(phone_config_request_t *request, phone_config_response_t *response) {
    if (s_stopping || s_request_queue == NULL || s_response_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    request->request_id = ++s_next_request_id;
    if (xQueueSend(s_request_queue, request, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    TickType_t start = xTaskGetTickCount();
    for (;;) {
        if (s_stopping) return ESP_ERR_INVALID_STATE;
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= PHONE_CONFIG_WAIT_TICKS) return ESP_ERR_TIMEOUT;
        TickType_t remaining = PHONE_CONFIG_WAIT_TICKS - elapsed;
        TickType_t wait = remaining < pdMS_TO_TICKS(25) ? remaining : pdMS_TO_TICKS(25);
        if (xQueueReceive(s_response_queue, response, wait) != pdTRUE) {
            continue;
        }
        if (response->request_id == request->request_id) {
            return response->status;
        }
        ESP_LOGW(TAG, "Discarded stale response id %lu while waiting for %lu",
                 (unsigned long)response->request_id, (unsigned long)request->request_id);
    }
}

static void add_config_json(cJSON *object, const car_config_packet_t *config) {
    cJSON_AddNumberToObject(object, "st_gyro_gain", config->st_gyro_gain);
    cJSON_AddNumberToObject(object, "st_sub_trim", config->st_sub_trim);
    cJSON_AddNumberToObject(object, "st_epa_left", config->st_epa_left);
    cJSON_AddNumberToObject(object, "st_epa_right", config->st_epa_right);
    cJSON_AddBoolToObject(object, "st_reverse", config->st_reverse);
    cJSON_AddNumberToObject(object, "st_curve", config->st_curve);
    cJSON_AddNumberToObject(object, "th_sub_trim", config->th_sub_trim);
    cJSON_AddNumberToObject(object, "th_epa_forward", config->th_epa_forward);
    cJSON_AddNumberToObject(object, "th_epa_backward", config->th_epa_backward);
    cJSON_AddBoolToObject(object, "th_reverse", config->th_reverse);
    cJSON_AddNumberToObject(object, "th_curve", config->th_curve);
}

static cJSON *create_state_json(const phone_config_response_t *response) {
    cJSON *root = cJSON_CreateObject();
    cJSON *profiles = cJSON_CreateArray();
    cJSON *macs = cJSON_CreateArray();
    cJSON *target_mac = cJSON_CreateArray();
    if (root == NULL || profiles == NULL || macs == NULL || target_mac == NULL) {
        cJSON_Delete(root);
        cJSON_Delete(profiles);
        cJSON_Delete(macs);
        cJSON_Delete(target_mac);
        return NULL;
    }

    cJSON_AddBoolToObject(root, "dev_mode_active", response->dev_mode_active);
    cJSON_AddNumberToObject(root, "active_profile_id", response->active_profile_id);
    cJSON_AddNumberToObject(root, "editing_profile_id", response->editing_profile_id);
    cJSON_AddNumberToObject(root, "radio_target_id", response->radio_target_id);

    for (size_t i = 0; i < 6; i++) {
        cJSON_AddItemToArray(target_mac, cJSON_CreateNumber(response->radio_target_mac[i]));
    }
    cJSON_AddItemToObject(root, "radio_target_mac", target_mac);

    for (size_t i = 0; i < CAR_MAX_COUNT; i++) {
        cJSON *profile = cJSON_CreateObject();
        cJSON *mac = cJSON_CreateArray();
        if (profile == NULL || mac == NULL) {
            cJSON_Delete(profile);
            cJSON_Delete(mac);
            cJSON_Delete(root);
            cJSON_Delete(profiles);
            cJSON_Delete(macs);
            return NULL;
        }
        add_config_json(profile, &response->profiles[i]);
        cJSON_AddItemToArray(profiles, profile);
        for (size_t j = 0; j < 6; j++) {
            cJSON_AddItemToArray(mac, cJSON_CreateNumber(response->profile_macs[i][j]));
        }
        cJSON_AddItemToArray(macs, mac);
    }
    cJSON_AddItemToObject(root, "profiles", profiles);
    cJSON_AddItemToObject(root, "profile_macs", macs);
    return root;
}

static const char *error_message(esp_err_t err) {
    switch (err) {
        case ESP_ERR_INVALID_ARG: return "Geçersiz ayar veya profil verisi.";
        case ESP_ERR_INVALID_STATE: return "Bu işlem yalnızca Dev Mode açıkken yapılabilir.";
        case ESP_ERR_TIMEOUT: return "Logic_Task yanıt vermedi; tekrar deneyin.";
        default: return "İstek işlenemedi.";
    }
}

static esp_err_t send_json(httpd_req_t *request, cJSON *root) {
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (json == NULL) return ESP_ERR_NO_MEM;
    httpd_resp_set_type(request, "application/json");
    esp_err_t err = httpd_resp_send(request, json, HTTPD_RESP_USE_STRLEN);
    cJSON_free(json);
    return err;
}

static esp_err_t index_handler(httpd_req_t *request) {
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    return httpd_resp_send(request, (const char *)phone_config_html, phone_config_html_size);
}

static esp_err_t api_handler(httpd_req_t *http_request) {
    const phone_route_t *route = http_request->user_ctx;
    phone_config_request_t request_data = {0};
    phone_config_response_t response_data = {0};
    request_data.type = route->request_type;

    if (route->method == HTTP_POST) {
        esp_err_t parse_error;
        cJSON *root = read_json_body(http_request, &parse_error);
        if (root == NULL) return send_error(http_request, parse_error, "JSON isteği geçersiz.");

        bool valid = cJSON_IsObject(root) && parse_profile_id(root, &request_data.profile_id);
        if (valid && route->request_type == PHONE_CONFIG_REQUEST_UPDATE_CONFIG) {
            valid = parse_config(root, &request_data.config);
        } else if (valid && route->request_type == PHONE_CONFIG_REQUEST_UPDATE_MAC) {
            valid = parse_mac(root, request_data.mac);
        }
        cJSON_Delete(root);
        if (!valid) return send_error(http_request, ESP_ERR_INVALID_ARG, "İstek alanları geçersiz.");
    }

    esp_err_t err = enqueue_and_wait(&request_data, &response_data);
    if (err != ESP_OK) return send_error(http_request, err, error_message(err));

    if (request_data.type == PHONE_CONFIG_REQUEST_GET_STATE) {
        cJSON *state = create_state_json(&response_data);
        return state == NULL ? ESP_ERR_NO_MEM : send_json(http_request, state);
    }

    cJSON *result = cJSON_CreateObject();
    if (result == NULL) return ESP_ERR_NO_MEM;
    cJSON_AddBoolToObject(result, "ok", true);
    return send_json(http_request, result);
}

static esp_err_t cleanup_ap(void) {
    s_stopping = true;
    esp_err_t result = ESP_OK;
    if (s_http_server != NULL) {
        esp_err_t err = httpd_stop(s_http_server);
        if (err == ESP_OK) {
            s_http_server = NULL;
        } else {
            ESP_LOGE(TAG, "Failed to stop HTTP server during cleanup: %s", esp_err_to_name(err));
            result = err;
        }
    }
    if (s_ap_netif != NULL) {
        esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) {
            esp_netif_destroy_default_wifi(s_ap_netif);
            s_ap_netif = NULL;
        } else {
            ESP_LOGE(TAG, "Failed to disable AP during cleanup: %s", esp_err_to_name(err));
            if (result == ESP_OK) result = err;
        }
    }
    if (s_http_server == NULL && s_ap_netif == NULL) {
        if (s_request_queue != NULL) xQueueReset(s_request_queue);
        if (s_response_queue != NULL) xQueueReset(s_response_queue);
        s_request_queue = NULL;
        s_response_queue = NULL;
    }
    return result;
}

esp_err_t phone_config_server_start(QueueHandle_t request_queue, QueueHandle_t response_queue) {
    size_t ssid_length = strlen(RC_AP_SSID);
    size_t password_length = strlen(RC_AP_PASSWORD);
    if (request_queue == NULL || response_queue == NULL ||
        ssid_length == 0 || ssid_length > 31 ||
        password_length < 8 || password_length > 63 ||
        strcmp(RC_AP_PASSWORD, "CHANGE_THIS_PASSWORD") == 0) {
        ESP_LOGE(TAG, "AP cannot start: set a private password in lib/config/ap_credentials.h (see .example).");
        return ESP_ERR_INVALID_ARG;
    }
    if (s_http_server != NULL || s_ap_netif != NULL) return ESP_ERR_INVALID_STATE;

    s_request_queue = request_queue;
    s_response_queue = response_queue;
    if (!s_event_loop_ready) {
        esp_err_t err = esp_event_loop_create_default();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            cleanup_ap();
            return err;
        }
        s_event_loop_ready = true;
    }

    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (s_ap_netif == NULL) {
        cleanup_ap();
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) {
        cleanup_ap();
        return err;
    }

    wifi_config_t ap_config = {0};
    memcpy(ap_config.ap.ssid, RC_AP_SSID, ssid_length);
    ap_config.ap.ssid_len = (uint8_t)ssid_length;
    memcpy(ap_config.ap.password, RC_AP_PASSWORD, password_length);
    ap_config.ap.channel = 1;
    ap_config.ap.max_connection = 4;
    ap_config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap_config.ap.pmf_cfg.required = true;

    err = esp_wifi_set_config(WIFI_IF_AP, &ap_config);
    if (err == ESP_OK) err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err == ESP_OK) err = esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);
    if (err != ESP_OK) {
        cleanup_ap();
        return err;
    }

    httpd_config_t http_config = HTTPD_DEFAULT_CONFIG();
    http_config.max_uri_handlers = 8;
    http_config.lru_purge_enable = true;
    err = httpd_start(&s_http_server, &http_config);
    if (err != ESP_OK) {
        cleanup_ap();
        return err;
    }

    httpd_uri_t index_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = index_handler,
        .user_ctx = NULL
    };
    err = httpd_register_uri_handler(s_http_server, &index_uri);
    for (size_t i = 0; err == ESP_OK && i < sizeof(s_routes) / sizeof(s_routes[0]); i++) {
        httpd_uri_t uri = {
            .uri = s_routes[i].uri,
            .method = s_routes[i].method,
            .handler = api_handler,
            .user_ctx = (void *)&s_routes[i]
        };
        err = httpd_register_uri_handler(s_http_server, &uri);
    }
    if (err != ESP_OK) {
        cleanup_ap();
        return err;
    }

    s_stopping = false;
    ESP_LOGI(TAG, "Phone configuration AP started: SSID=%s, address=http://192.168.4.1",
             RC_AP_SSID);
    return ESP_OK;
}

esp_err_t phone_config_server_stop(void) {
    esp_err_t result = cleanup_ap();
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "Failed to stop phone configuration AP: %s", esp_err_to_name(result));
    }
    return result;
}
