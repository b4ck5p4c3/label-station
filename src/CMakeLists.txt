set(WIFI_CREDENTIALS_FILE "${CMAKE_CURRENT_LIST_DIR}/wifi_credentials.h")
if(NOT EXISTS "${WIFI_CREDENTIALS_FILE}")
    message(FATAL_ERROR
        "Missing ${WIFI_CREDENTIALS_FILE}. "
        "Copy wifi_credentials.example.h to wifi_credentials.h and fill in your Wi-Fi settings.")
endif()

FILE(GLOB_RECURSE app_sources ${CMAKE_CURRENT_LIST_DIR}/*.c)

idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_wifi esp_event esp_netif nvs_flash esp_http_server lwip mdns
)
