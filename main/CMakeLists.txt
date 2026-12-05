idf_build_get_property(target IDF_TARGET)
if(target STREQUAL "esp32s3")
    set(output_sources "output_stopwatch.c" "notification_filter.c" "notification_feedback.c" "fonts/notification_font.c")
    set(output_dependencies json nvs_flash esp_driver_usb_serial_jtag)
    set(output_resources "notification_rules.json")
else()
    set(output_sources "output_console.c")
endif()

idf_component_register(SRCS "poc.c" ${output_sources}
                       PRIV_REQUIRES ancs_client ${output_dependencies}
                       EMBED_TXTFILES ${output_resources})
