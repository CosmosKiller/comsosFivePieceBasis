idf_component_register(SRCS "src/bridge_cmd.c"
                       INCLUDE_DIRS "include"
                       REQUIRES freertos esp_timer)

# Hosted APIs come from the app's esp_hosted dependency (host or slave).
idf_component_optional_requires(PRIVATE esp_hosted)
