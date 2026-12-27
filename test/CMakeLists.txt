# Host tests for the pure parts of the firmware (no ESP-IDF needed):
#   cmake -S test -B build-host && cmake --build build-host -j && ctest --test-dir build-host --output-on-failure
cmake_minimum_required(VERSION 3.16)
project(abs_reader_t5_host C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()
add_compile_options(-Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer)
add_link_options(-fsanitize=address,undefined)
add_compile_definitions(_DEFAULT_SOURCE _POSIX_C_SOURCE=200809L)
if(APPLE)
    # _POSIX_C_SOURCE hides mkdtemp and friends in macOS's headers; and Mono's framework, if
    # installed, has a jpeglib.h far older than its libjpeg: look at Homebrew's first.
    add_compile_definitions(_DARWIN_C_SOURCE)
    set(CMAKE_FIND_FRAMEWORK LAST)
endif()

set(FW ${CMAKE_CURRENT_SOURCE_DIR}/../main)
set(COMP ${CMAKE_CURRENT_SOURCE_DIR}/../components)

add_library(cjson STATIC ${COMP}/cjson/cJSON.c)
target_include_directories(cjson PUBLIC ${COMP}/cjson)
target_compile_options(cjson PRIVATE -w)

enable_testing()
# ABS client, config.json, sync (owner: main/abs, main/sync)
add_subdirectory(sync)
# EPUB conversion, positions, CFIs, layout (owner: main/book)
add_subdirectory(book)
# Cover art: JPEG decoding, the .rdc images, the Asleep screen (main/cover, main/ui/ui_sleep.c)
add_subdirectory(cover)
# Glyphs unpacked once: same pixels as epdiy, memory budget (main/fonts/rd_font_cache.c)
add_subdirectory(fonts)
# Phone setup: form fields, key and server checks, the QR encoder (main/net/rd_setup_form.c)
add_subdirectory(setup)
# Power policies: button and touch waits, battery level shown, Wi-Fi back-off (main/board, main/net)
add_subdirectory(power)
# Wi-Fi: rd_wifi.c against a model of the ESP-IDF station driver (main/net/rd_wifi.c)
add_subdirectory(wifi)
# The library screens: Reading, On this reader, Search (main/ui/ui_library.c)
add_subdirectory(ui)
