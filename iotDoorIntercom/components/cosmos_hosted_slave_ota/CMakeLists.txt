idf_component_register(
    SRCS "cosmos_hosted_slave_ota.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_partition esp_app_format bootloader_support freertos nvs_flash
    # Managed component name from espressif/esp_hosted in p4_app idf_component.yml
    PRIV_REQUIRES espressif__esp_hosted mbedtls
)

# Flash staged network_adapter.bin into the slave_fw partition with `idf.py flash`.
set(SLAVE_FW_BIN "${CMAKE_SOURCE_DIR}/slave_fw_bin/network_adapter.bin")
if(CONFIG_COSMOS_HOSTED_SLAVE_OTA AND EXISTS "${SLAVE_FW_BIN}")
    # Offset matches p4_app/partitions.csv slave_fw row.
    set(SLAVE_FW_OFFSET "0x830000")
    message(STATUS "CosmOS: will flash C6 network_adapter into slave_fw @ ${SLAVE_FW_OFFSET}")
    esptool_py_flash_to_partition(flash "slave_fw" "${SLAVE_FW_BIN}")
elseif(CONFIG_COSMOS_HOSTED_SLAVE_OTA)
    message(WARNING "CosmOS: slave_fw_bin/network_adapter.bin missing — run scripts/build_c6.sh first; C6 OTA partition will not be flashed")
endif()
