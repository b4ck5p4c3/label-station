set(WIFI_CREDENTIALS_FILE "${CMAKE_CURRENT_LIST_DIR}/wifi_credentials.h")
if(NOT EXISTS "${WIFI_CREDENTIALS_FILE}")
    message(FATAL_ERROR
        "Missing ${WIFI_CREDENTIALS_FILE}. "
        "Copy wifi_credentials.example.h to wifi_credentials.h and fill in your Wi-Fi settings.")
endif()

set(PNGDEC_DIR "${CMAKE_CURRENT_LIST_DIR}/../third_party/PNGdec/src")
if(NOT EXISTS "${PNGDEC_DIR}/PNGdec.h")
    message(FATAL_ERROR
        "Missing firmware/third_party/PNGdec submodule. "
        "Run git submodule update --init --recursive.")
endif()

FILE(GLOB_RECURSE app_sources ${CMAKE_CURRENT_LIST_DIR}/*.c)
set(PNGDEC_SOURCES
    "${PNGDEC_DIR}/adler32.c"
    "${PNGDEC_DIR}/crc32.c"
    "${PNGDEC_DIR}/inffast.c"
    "${PNGDEC_DIR}/inflate.c"
    "${PNGDEC_DIR}/inftrees.c"
    "${PNGDEC_DIR}/zutil.c"
)
list(APPEND app_sources ${PNGDEC_SOURCES})

idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "." "${CMAKE_CURRENT_LIST_DIR}/arduino_compat" "${PNGDEC_DIR}"
    PRIV_REQUIRES esp_wifi esp_event esp_netif nvs_flash esp_http_server lwip mdns
)
set_source_files_properties(${PNGDEC_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")
