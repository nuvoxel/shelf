# The Panel's sources, without its screens and its machine, and the shelf's own.
set(P "../panel/main")
set(C "../../common")
idf_component_register(
    SRCS "shelf_main.c" "shelf_core.c" "bus.c" "cloud.c" "leds.c" "shelf_ui.c" "shelf_api.c"
         "${C}/shelf_proto.c" "${C}/slot_map.c" "${C}/swd.c"
         "${P}/bsp_ws43.c" "${P}/eth.c" "${P}/halo.c" "${P}/gateway.c" "${P}/spoolman.c" "${P}/spoolman_rules.c" "${P}/zebra_hs.c" "${P}/lp.c"
         "${P}/gw_bambu.c" "${P}/bambu_status.c" "${P}/bambu_slot.c" "${P}/ruida_proto.c" "${P}/prusa_status.c" "${P}/flashforge_status.c"
         "${P}/http_once.c" "${P}/gw_sdcp.c" "${P}/sdcp_proto.c" "${P}/fonts/mmk_roboto.c"
         "${P}/panel_model.c" "${P}/gcode_scan.c" "${P}/fiq_report.c" "${P}/panel_id.c" "${P}/machine_choice.c" "${P}/machine_view.c"
         "${P}/netcfg.c" "${P}/prefs.c" "${P}/ota.c" "${P}/update.c" "${P}/webapi.c" "${P}/panel_wifi.c" "${P}/mdns_lite.c" "${P}/console.c"
         "${P}/logbuf.c" "${P}/memstat.c" "${P}/psram_task.c" "${P}/screenshot.c" "${P}/crash.c" "${P}/gamepad.c" "${P}/gp_ble.c" "${P}/gp_hid.c" "${P}/rgp.c"
    INCLUDE_DIRS "." "${P}" "${C}"
    EMBED_TXTFILES "${P}/certs/bambu_ca.pem"
    EMBED_FILES "${CMAKE_BINARY_DIR}/bay.bin"
    REQUIRES nvs_flash esp_netif esp_event lwip esp_timer esp_eth esp_driver_gpio esp_driver_i2c esp_driver_ledc esp_driver_twai esp_lcd esp_psram
             mqtt json mbedtls nv_update esp_app_format app_update esp_http_server esp_http_client console espcoredump esp_partition spi_flash
             esp_wifi bt esp_hosted lvgl esp_lvgl_port esp_lcd_st7701 esp_lcd_touch esp_lcd_touch_gt911 led_strip)
# webapi.c calls webapi_more() (shelf_api.c) when it is built with this. In the Panel it also
# turns on Wi-Fi setup from a phone, which this has not got, so it is set for that file alone.
set_source_files_properties("${P}/webapi.c" PROPERTIES COMPILE_DEFINITIONS "CONFIG_FILLA_PANEL_WIFI_SETUP=1")
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler" "-Wl,--wrap=xTaskCreatePinnedToCore" "-Wl,--wrap=vTaskDelete")
