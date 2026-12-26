idf_component_register(SRCS "storage.c"
                            "sd_svc.c"
                            "wifi_svc.c"
                            "time_svc.c"
                            "ota_svc.c"
                            "ota_health.c"
                            "bt_svc.c"
                            "mqtt_svc.c"
                            "store_svc.c"
                            "net_worker.c"
                            "weather_svc.c"
                            "i2c_scan.c"
                            "rtc_time.c"
                       INCLUDE_DIRS "include"
                       REQUIRES hub_core esp_event esp_wifi esp_netif esp_http_server
                                esp_http_client app_update esp_app_format mbedtls bt mqtt
                                littlefs fatfs sdmmc esp_driver_sdmmc esp_driver_i2c
                                nvs_flash espcoredump pcf85063 esp_timer cjson
                       PRIV_REQUIRES esp32_s3_touch_lcd_4)
