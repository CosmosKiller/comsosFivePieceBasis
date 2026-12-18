set(COSMOS_IOT "${CMAKE_CURRENT_LIST_DIR}/../..")
set(COSMOS_P4 "${COSMOS_IOT}/p4")
set(COSMOS_C6 "${COSMOS_IOT}/c6")
set(COSMOS_SHARED "${COSMOS_IOT}/shared/include")
set(COSMOS_TASKS "${CMAKE_CURRENT_LIST_DIR}/../tasks")

set(MAIN_SRCS
    "main.cpp"
    "${COSMOS_C6}/security_endpoints.cpp"
    "${COSMOS_P4}/av_video.c"
    "${COSMOS_P4}/av_audio.c"
    "${COSMOS_P4}/rtsp_av_task.c"
    "${COSMOS_P4}/cosmos_p4_security_io.c"
    "${COSMOS_P4}/cosmos_p4_audio.c"
    "${COSMOS_P4}/door_intercom_task.cpp"
    "${COSMOS_P4}/security_module_task.cpp"
    "${COSMOS_P4}/panic_alarm_task.c"
    "${COSMOS_P4}/evt_service_task.c"
)

if(CONFIG_CUSTOM_DEVICE_INFO_PROVIDER AND CONFIG_SUPPORT_FIXED_LABEL_CLUSTER)
    list(APPEND MAIN_SRCS
         "$ENV{ESP_MATTER_PATH}/connectedhomeip/connectedhomeip/src/platform/ESP32/ESP32DeviceInfoProvider.cpp"
         "$ENV{ESP_MATTER_PATH}/connectedhomeip/connectedhomeip/src/platform/ESP32/StaticESP32DeviceInfoProvider.cpp")
endif()

idf_component_register(
    SRCS ${MAIN_SRCS}
    INCLUDE_DIRS
        "."
        "${COSMOS_SHARED}"
        "${COSMOS_P4}"
        "${COSMOS_C6}"
        "${COSMOS_TASKS}"
    REQUIRES
        esp_matter
        cosmos_matter_common
        cosmos_hosted_slave_ota
        nvs_flash
        esp_wifi
        esp_event
        esp_netif
        esp_timer
        driver
        freertos
        espressif__esp_codec_dev
        espressif__esp_audio_codec
        espressif__esp_h264
        espressif__esp_video
        espressif__esp_cam_sensor
        esp_driver_i2c
        esp_mm
)

set_property(TARGET ${COMPONENT_LIB} PROPERTY CXX_STANDARD 17)
target_compile_options(${COMPONENT_LIB} PRIVATE "-DCHIP_HAVE_CONFIG_H")
