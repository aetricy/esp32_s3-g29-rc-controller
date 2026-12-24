# Disable PlatformIO automatic source scanning and adopt standard ESP-IDF structure
FILE(GLOB_RECURSE SOURCES "main.c" "main.cpp" "*.c" "*.cpp")
set(PHONE_CONFIG_DIR "${CMAKE_CURRENT_LIST_DIR}/../lib/AP_phone")
set(PHONE_CONFIG_HTML "${PHONE_CONFIG_DIR}/phone_config.html")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PHONE_CONFIG_HTML}")
file(READ "${PHONE_CONFIG_HTML}" PHONE_CONFIG_HTML_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1, " PHONE_CONFIG_HTML_BYTES "${PHONE_CONFIG_HTML_HEX}")
set(PHONE_CONFIG_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/phone_config_html.c")
file(WRITE "${PHONE_CONFIG_SOURCE}"
    "#include <stddef.h>\n#include <stdint.h>\nconst uint8_t phone_config_html[] = {${PHONE_CONFIG_HTML_BYTES}0x00};\nconst size_t phone_config_html_size = sizeof(phone_config_html) - 1;\n"
)

idf_component_register(
    SRCS ${SOURCES} "${PHONE_CONFIG_DIR}/phone_config_server.c" "${PHONE_CONFIG_SOURCE}"
    INCLUDE_DIRS "." "${PHONE_CONFIG_DIR}"
    REQUIRES esp_http_server esp_netif esp_event esp_wifi esp_timer nvs_flash cjson
)
