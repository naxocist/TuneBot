# TuneBot main component.
#
# The active application is chosen by the PlatformIO environment through
# -DTUNEBOT_APP=<gateway|sensor-node> (set in platformio.ini).

if(NOT DEFINED TUNEBOT_APP)
    set(TUNEBOT_APP "sensor-node")
    message(STATUS "TUNEBOT_APP not set, defaulting to '${TUNEBOT_APP}'")
endif()

if(TUNEBOT_APP STREQUAL "gateway")
    if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/gateway/secrets.h")
        message(FATAL_ERROR
            "Missing src/gateway/secrets.h")
    endif()
    set(tunebot_srcs
        "gateway/main.c"
        "gateway/room_sensors.c"
        "gateway/ds18b20.c"
        "gateway/stand.c"
        "gateway/network.c"
        "gateway/backlog.c"
        "gateway/cloud.c"
        "gateway/ota.c")
    set(tunebot_include_dirs
        "." "shared" "gateway")
    set(tunebot_requires
        driver esp_driver_gpio esp_adc esp_timer esp_wifi esp_netif esp_event nvs_flash
        esp_http_client esp_http_server app_update esp_app_format mbedtls lwip)
elseif(TUNEBOT_APP STREQUAL "sensor-node")
    set(tunebot_srcs
        "sensor-node/main.c"
        "sensor-node/audio.c"
        "sensor-node/yin.c"
        "sensor-node/dsp.c"
        "sensor-node/tuning.c"
        "sensor-node/mpu6050.c"
        "sensor-node/panel.c"
        "sensor-node/espnow_link.c")
    set(tunebot_include_dirs
        "." "shared" "sensor-node")
    set(tunebot_requires
        driver esp_driver_gpio esp_adc esp_timer esp_wifi esp_netif esp_event nvs_flash)
else()
    message(FATAL_ERROR
        "Unknown TUNEBOT_APP='${TUNEBOT_APP}' (expected 'gateway' or 'sensor-node')")
endif()

idf_component_register(
    SRCS ${tunebot_srcs}
    INCLUDE_DIRS ${tunebot_include_dirs}
    PRIV_REQUIRES ${tunebot_requires}
)
