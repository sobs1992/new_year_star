idf_component_register(SRCS "new_year_star.c" "button.c" "egg.c" "led_music.c" "sensor.c" "settings.c"
                            "status.c" "storage.c" "sysinfo.c" "tracks.c"
                            # Playback: what plays and the sources it plays from
                            "player/player.c" "player/stream.c" "player/icy.c"
                            "player/dlna.c" "player/airplay.c" "player/spotify.cpp"
                            # Wi-Fi and the HTTP server with the pages and the API
                            "web/wifi.c" "web/web.c"
                    INCLUDE_DIRS "." "player" "web"
                    REQUIRES esp_driver_gpio esp_driver_i2s esp_driver_uart esp_wifi esp_netif esp_event
                             esp_http_client esp_http_server esp_timer mbedtls nvs_flash dns_server cspot
                             esp_driver_tsens esp_app_format spi_flash
                    EMBED_FILES "../assets/index.html" "../assets/system.html" "../assets/egg.html")

# Easter egg sounds: assets/egg/knock1.mp3 and knock2.mp3, your own, not in git. A missing one is
# left out (EGG_KNOCKn tells egg.c); the firmware builds without any. Checked when the project
# is configured: after adding or removing one run "idf.py reconfigure".
foreach(n 1 2)
    set(knock "${CMAKE_CURRENT_LIST_DIR}/../assets/egg/knock${n}.mp3")
    if(EXISTS "${knock}")
        target_add_binary_data(${COMPONENT_LIB} "${knock}" BINARY) # _binary_knock<n>_mp3_start
        target_compile_definitions(${COMPONENT_LIB} PRIVATE EGG_KNOCK${n}=1)
    endif()
endforeach()

# Image of the "storage" partition with the bundled tracks. Not flashed by "idf.py flash",
# so tracks uploaded via the web UI survive firmware updates; load it with "idf.py storage-flash".
littlefs_create_partition_image(storage ../assets/tracks)
