# Main component: RTSP A/V + Matter stream gate + siren + PIR (no doorbell/tamper)

idf_component_register(SRCS "main.cpp" "matter_task.cpp" "pir_presence_task.cpp"
                            "person_detect_task.cpp" "relay_task.cpp"
                            "cam_task.c" "panic_alarm_task.c"
                            "pdm_mic_task.c" "rtsp_stream_task.c"
                       INCLUDE_DIRS "." "../tasks"
                       REQUIRES esp_matter cosmos_matter_common cosmos_battery esp_psram
                                pedestrian_detect esp_driver_i2s)

set_property(TARGET ${COMPONENT_LIB} PROPERTY CXX_STANDARD 17)
target_compile_options(${COMPONENT_LIB} PRIVATE
    "-DCHIP_HAVE_CONFIG_H"
    -Os
    -ffunction-sections
    -fdata-sections
)
