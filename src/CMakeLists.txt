# TuneBot main component.
#
# The active application is chosen by the PlatformIO environment through
# -DTUNEBOT_APP=<gateway|sensor-node> (set in platformio.ini). This keeps both
# boards in one project without compiling two app_main() functions at once.

if(NOT DEFINED TUNEBOT_APP)
    set(TUNEBOT_APP "sensor-node")
    message(STATUS "TUNEBOT_APP not set, defaulting to '${TUNEBOT_APP}'")
endif()

if(TUNEBOT_APP STREQUAL "gateway")
    if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/gateway/secrets.h")
        message(FATAL_ERROR
            "Missing src/gateway/secrets.h. Copy src/gateway/secrets.example.h "
            "to src/gateway/secrets.h and fill in your Wi-Fi, ThingSpeak and "
            "Discord values.")
    endif()
    set(tunebot_srcs
        "gateway/gateway.c")
    set(tunebot_include_dirs
        "." "shared" "gateway")
    set(tunebot_requires
        driver esp_adc esp_timer esp_wifi esp_netif esp_event nvs_flash
        esp_http_client mbedtls)
elseif(TUNEBOT_APP STREQUAL "sensor-node")
    set(tunebot_srcs
        "sensor-node/main.c"
        "sensor-node/audio.c"
        "sensor-node/yin.c"
        "sensor-node/tuning.c"
        "sensor-node/mpu6050.c"
        "sensor-node/espnow_link.c")
    set(tunebot_include_dirs
        "." "shared" "sensor-node")
    set(tunebot_requires
        driver esp_adc esp_timer esp_wifi esp_netif esp_event nvs_flash)
else()
    message(FATAL_ERROR
        "Unknown TUNEBOT_APP='${TUNEBOT_APP}' (expected 'gateway' or 'sensor-node')")
endif()

idf_component_register(
    SRCS ${tunebot_srcs}
    INCLUDE_DIRS ${tunebot_include_dirs}
    PRIV_REQUIRES ${tunebot_requires}
)
