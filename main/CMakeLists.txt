# Every .c under main/ (board, storage, net, abs, sync, book, ui, app, fonts, console, cover): new
# files need no edit here, but re-run cmake (idf.py reconfigure) after adding one.
file(GLOB_RECURSE MAIN_SRCS "${CMAKE_CURRENT_LIST_DIR}/*.c")

idf_component_register(
    SRCS ${MAIN_SRCS}
    INCLUDE_DIRS "." "board" "storage" "net" "abs" "sync" "book" "ui" "app" "fonts" "console" "cover"
    REQUIRES
        epdiy cjson miniz
        esp_http_client esp-tls mbedtls esp_wifi esp_netif esp_event lwip
        nvs_flash fatfs sdmmc esp_driver_sdspi esp_driver_spi
        esp_driver_i2c esp_driver_gpio esp_driver_ledc esp_driver_usb_serial_jtag
        esp_timer esp_pm console esp_rom)

# The UI fonts carry right-to-left glyph names in comments; GCC's bidi warning is noise there.
set_source_files_properties(
    ${CMAKE_CURRENT_LIST_DIR}/fonts/ui_fonts.c
    ${CMAKE_CURRENT_LIST_DIR}/fonts/reader_fonts.c
    PROPERTIES COMPILE_OPTIONS "-Wno-bidi-chars")
