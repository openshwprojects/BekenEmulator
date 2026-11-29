idf_component_register(SRCS "wifi_smoke.c" INCLUDE_DIRS "."
                       REQUIRES esp_wifi esp_event esp_netif nvs_flash esp_http_server)
if(WIFI_SMOKE_OPEN)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE WIFI_SMOKE_OPEN=1)
endif()
if(WIFI_SMOKE_STATION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE WIFI_SMOKE_STATION=1)
endif()
