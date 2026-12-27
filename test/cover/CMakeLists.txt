# Cover art host tests (main/cover, main/ui/ui_sleep.c, gfx_image4 in main/board/gfx.c): the
# built-in JPEG decoder against libjpeg, the PNG decoder against libpng, tone/resample/dither,
# the .rdc format, and the Asleep screen rendered to PNGs. rd_cover_core (main/cover with
# libjpeg standing in for the device's decoders) is defined in test/book, which uses it too.

# The UI drawing the Asleep screen uses: gfx + the UI fonts on the host stand-in for epdiy.
add_library(rd_ui_host STATIC
    ${FW}/board/gfx.c
    ${FW}/fonts/ui_fonts.c
    ${FW}/ui/ui_sleep.c
)
target_include_directories(rd_ui_host PUBLIC ${FW}/board ${FW}/fonts ${FW}/ui)
# rd_book_core for rd_font_write (main/fonts/rd_font_cache.c), which gfx draws text with.
target_link_libraries(rd_ui_host PUBLIC rd_cover_core rd_book_core rd_epdiy_host)
set_source_files_properties(${FW}/fonts/ui_fonts.c PROPERTIES COMPILE_OPTIONS "-fno-sanitize=all;-O1;$<$<C_COMPILER_ID:GNU>:-Wno-bidi-chars>")

add_executable(test_cover test_cover.c)
target_link_libraries(test_cover PRIVATE rd_ui_host rd_book_testutil)
add_test(NAME cover COMMAND test_cover ${CMAKE_CURRENT_BINARY_DIR}/work)
set_tests_properties(cover PROPERTIES ENVIRONMENT "RD_RENDER_DIR=${CMAKE_CURRENT_BINARY_DIR}/render")

# The PNG decoder (main/cover/rd_png.c) against libpng: every colour type, depth, interlace and
# transparency, at reductions 1 to 3, plus damaged and oversized files.
find_package(PNG REQUIRED)
find_package(ZLIB REQUIRED)
add_executable(test_png test_png.c)
target_link_libraries(test_png PRIVATE rd_cover_core PNG::PNG ZLIB::ZLIB)
add_test(NAME cover_png COMMAND test_png)

# The built-in JPEG decoder (main/cover/rd_jpeg.c) on flat-block files written by the test
# itself, so it needs no libjpeg: unusual sampling factors, restart intervals, extreme terms.
add_executable(test_jpeg_builtin test_jpeg_builtin.c)
target_link_libraries(test_jpeg_builtin PRIVATE rd_cover_core)
add_test(NAME cover_jpeg_builtin COMMAND test_jpeg_builtin)
