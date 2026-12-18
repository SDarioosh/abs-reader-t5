# Cover art host tests (main/cover, main/ui/ui_sleep.c, gfx_image4 in main/board/gfx.c): the
# built-in JPEG decoder against libjpeg, tone/resample/dither, the .rdc format, and the Asleep
# screen rendered to PNGs. On the host rd_jpeg_decode_grey() is libjpeg (test/host); the
# device's ROM TJpgDec glue (main/cover/rd_jpeg_esp.c) is not built here.

find_package(JPEG REQUIRED)

add_library(rd_cover_core STATIC
    ${FW}/cover/rd_cover.c
    ${FW}/cover/rd_jpeg.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../host/rd_jpeg_libjpeg.c
)
target_include_directories(rd_cover_core PUBLIC ${FW}/cover)
target_link_libraries(rd_cover_core PUBLIC JPEG::JPEG m)

# The UI drawing the Asleep screen uses: gfx + the UI fonts on the host stand-in for epdiy.
add_library(rd_ui_host STATIC
    ${FW}/board/gfx.c
    ${FW}/fonts/ui_fonts.c
    ${FW}/ui/ui_sleep.c
)
target_include_directories(rd_ui_host PUBLIC ${FW}/board ${FW}/fonts ${FW}/ui)
target_link_libraries(rd_ui_host PUBLIC rd_cover_core rd_epdiy_host)
set_source_files_properties(${FW}/fonts/ui_fonts.c PROPERTIES COMPILE_OPTIONS "-fno-sanitize=all;-O1;-Wno-bidi-chars")

add_executable(test_cover test_cover.c)
target_link_libraries(test_cover PRIVATE rd_ui_host rd_book_testutil)
add_test(NAME cover COMMAND test_cover ${CMAKE_CURRENT_BINARY_DIR}/work)
set_tests_properties(cover PROPERTIES ENVIRONMENT "RD_RENDER_DIR=${CMAKE_CURRENT_BINARY_DIR}/render")
