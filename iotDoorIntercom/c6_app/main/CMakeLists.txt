set(COSMOS_IOT "${CMAKE_CURRENT_LIST_DIR}/../..")
set(COSMOS_C6 "${COSMOS_IOT}/c6")
set(COSMOS_SHARED "${COSMOS_IOT}/shared/include")

set(MAIN_SRCS
    "main.cpp"
    "${COSMOS_C6}/security_endpoints.cpp")

if(CONFIG_CUSTOM_DEVICE_INFO_PROVIDER AND CONFIG_SUPPORT_FIXED_LABEL_CLUSTER)
    list(APPEND MAIN_SRCS
         "$ENV{ESP_MATTER_PATH}/connectedhomeip/connectedhomeip/src/platform/ESP32/ESP32DeviceInfoProvider.cpp"
         "$ENV{ESP_MATTER_PATH}/connectedhomeip/connectedhomeip/src/platform/ESP32/StaticESP32DeviceInfoProvider.cpp")
endif()

idf_component_register(SRCS ${MAIN_SRCS}
                       INCLUDE_DIRS "." "${COSMOS_SHARED}" "${COSMOS_C6}"
                       REQUIRES esp_matter cosmos_matter_common cosmos_hosted_bridge nvs_flash)

set_property(TARGET ${COMPONENT_LIB} PROPERTY CXX_STANDARD 17)
target_compile_options(${COMPONENT_LIB} PRIVATE "-DCHIP_HAVE_CONFIG_H")
