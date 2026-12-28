idf_component_register(SRCS "main.c" "i2c_dev.c" "axp.c" "parked.c" "touch.c" "display.c" "buttons.c" "clock.c" "clock_model.c" "clock_rtc.c" "evlog.c" "crashlog.c"
                            "faces.c" "face_analog.c" "face_calendar.c" "face_railroad.c"
                            "fonts/font_railroad_64.c" "fonts/font_railroad_54.c" "fonts/font_railroad_46.c" "fonts/font_railroad_28.c" "fonts/font_railroad_20.c" "controller.c" "settings.c" "net.c" "ntp.c" "tz.c" "improv.c" "settings_ui.c" "splash.c" "battlog.c" "battery.c" "battery_model.c" "display_dma.c" "lowpower.c" "usb_link.c"
                       INCLUDE_DIRS "."
                       REQUIRES driver esp_driver_tsens esp_timer esp_hw_support esp_system esp_partition heap nvs_flash esp_wifi espcoredump
                                esp_netif esp_event lwip esp_driver_usb_serial_jtag esp_lcd board)
