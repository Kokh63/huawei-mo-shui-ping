idf_component_register(
    SRCS
        "main.c"
        "web_server.c"
        "epd_panel.c"
        "test_patterns.c"
        "app/refresh_policy.c"
        "display/rotation.c"
        "display/clock_waveform.c"
        "ble/ble_protocol.c"
        "ble/ble_commands.c"
        "storage/nvs_store.c"
        "storage/photo_store.c"
        "storage/font_store.c"
        "app/app_state.c"
        "app/refresh_queue.c"
        "net/wifi_manager.c"
        "net/wifi_scan.c"
        "net/wifi_provisioning.c"
        "net/ntp_manager.c"
        "net/weather_client.c"
        "ble/ble_upload.c"
        "display/manual_canvas.c"
        "display/font_bitmap.c"
        "ui/ui_app.c"
        "ui/ui_calendar.c"
        "ui/ui_photo.c"
    INCLUDE_DIRS "."
        "app"
        "display"
        "ble"
        "storage"
        "net"
        "ui"
    REQUIRES nvs_flash esp_wifi esp_event esp_netif esp_http_client esp_http_server esp-tls esp_rom
        esp_driver_uart esp_driver_gpio esp_driver_spi spi_flash
        esp_driver_usb_serial_jtag
    PRIV_REQUIRES esp_timer
)
