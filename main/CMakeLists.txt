set(FM1T_LOADER "${CMAKE_CURRENT_LIST_DIR}/../loader/wl82loader.bin")
if(NOT EXISTS "${FM1T_LOADER}")
    message(FATAL_ERROR
        "loader/wl82loader.bin is missing. Run `python3 tools/fetch_loader.py` first "
        "(it downloads JieLi's wl82 USB loader from jl-uboot-tool and checks its sha256).")
endif()

idf_component_register(
    SRCS "main.c" "log.c" "recovery.c" "usb_bot.c" "jieli_uboot.c" "transporter_proto.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES usb esp_driver_uart esp_driver_gpio esp_timer hal soc
    EMBED_FILES "${FM1T_LOADER}"
)
