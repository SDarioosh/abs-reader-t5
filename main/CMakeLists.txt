# Every .c under main/ (board, storage, net, abs, sync, book, ui, app, fonts, console, cover): new
# files need no edit here, but re-run cmake (idf.py reconfigure) after adding one.
file(GLOB_RECURSE MAIN_SRCS "${CMAKE_CURRENT_LIST_DIR}/*.c")
set(MAIN_REQUIRES
    epdiy cjson miniz
    esp_http_client esp-tls mbedtls esp_wifi esp_netif esp_event lwip
    nvs_flash fatfs sdmmc esp_driver_sdspi esp_driver_spi
    esp_driver_i2c esp_driver_gpio esp_driver_ledc esp_driver_usb_serial_jtag
    esp_timer esp_pm console esp_rom esp_https_ota app_update esp_app_format
    esp_http_server qrcodegen
    # for main/qemu/ (requirements can't depend on Kconfig values; these components are in
    # the normal build anyway, this only adds their headers to main's include path)
    esp_eth esp_driver_uart wear_levelling esp_partition)

# main/qemu/ is the emulator build only (CONFIG_RD_TARGET_QEMU, sdkconfig.qemu): it replaces the
# board, touch and Wi-Fi drivers with stubs and Ethernet (docs/TESTING.md "Emulator run").
if(CONFIG_RD_TARGET_QEMU)
    list(FILTER MAIN_SRCS EXCLUDE REGEX "/main/(board/rd_board|board/rd_touch|net/rd_wifi)\\.c$")
    set(MAIN_QEMU_INC "qemu")
else()
    list(FILTER MAIN_SRCS EXCLUDE REGEX "/main/qemu/")
endif()

idf_component_register(
    SRCS ${MAIN_SRCS}
    INCLUDE_DIRS "." "board" "storage" "net" "abs" "sync" "book" "ui" "app" "fonts" "console" "cover" ${MAIN_QEMU_INC}
    REQUIRES ${MAIN_REQUIRES})

# The UI fonts carry right-to-left glyph names in comments; GCC's bidi warning is noise there.
set_source_files_properties(
    ${CMAKE_CURRENT_LIST_DIR}/fonts/ui_fonts.c
    ${CMAKE_CURRENT_LIST_DIR}/fonts/reader_fonts.c
    PROPERTIES COMPILE_OPTIONS "-Wno-bidi-chars")

# At -O2 GCC sees through more snprintf calls and warns where cutting a long text is intended.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)
