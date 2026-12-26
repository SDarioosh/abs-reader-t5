# Book engine host tests (main/book, main/fonts): EPUB conversion, blocks and CFI paths, TOC,
# positions and CFIs, pagination invariants, and pages rendered to PNG for a look.
# Built with ASan/UBSan and -Werror from the parent file (vendored miniz without -Werror).
#
# Optional: -DRD_REAL_EPUB=/path/to/book.epub adds a test that converts and paginates a real
# EPUB and reports timings (see docs/TESTING.md).

find_package(ZLIB REQUIRED)
find_package(PNG REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(REPO ${CMAKE_CURRENT_SOURCE_DIR}/../..)

add_library(rd_miniz STATIC ${COMP}/miniz/miniz_tinfl.c)
target_include_directories(rd_miniz PUBLIC ${COMP}/miniz PRIVATE ${COMP}/miniz/shim)
target_compile_options(rd_miniz PRIVATE -w -Wno-error)

add_library(rd_epdiy_host STATIC ${CMAKE_CURRENT_SOURCE_DIR}/../host/epdiy_host.c)
target_include_directories(rd_epdiy_host PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../host)
target_link_libraries(rd_epdiy_host PUBLIC ZLIB::ZLIB)

# Cover art and book pictures (main/cover): defined here because the book engine decodes the
# pictures inside books with it; test/cover uses the same library. On the host
# rd_jpeg_decode_grey() is libjpeg (test/host); the device's ROM TJpgDec glue
# (main/cover/rd_jpeg_esp.c) is not built here.
find_package(JPEG REQUIRED)
add_library(rd_cover_core STATIC
    ${FW}/cover/rd_cover.c
    ${FW}/cover/rd_jpeg.c
    ${FW}/cover/rd_png.c
    ${CMAKE_CURRENT_SOURCE_DIR}/../host/rd_jpeg_libjpeg.c
)
target_include_directories(rd_cover_core PUBLIC ${FW}/cover)
target_link_libraries(rd_cover_core PUBLIC rd_miniz JPEG::JPEG m)

add_library(rd_book_core STATIC
    ${FW}/book/rd_zip.c
    ${FW}/book/rd_xml.c
    ${FW}/book/rd_xhtml.c
    ${FW}/book/rd_cache.c
    ${FW}/book/rd_convert.c
    ${FW}/book/rd_book.c
    ${FW}/book/rd_cfi.c
    ${FW}/book/rd_layout.c
    ${FW}/book/rd_images.c
    ${FW}/book/rd_hyph.c
    ${FW}/book/rd_pace.c
    ${FW}/book/rd_reading.c
    ${FW}/book/rd_bookinfo.c
    ${FW}/book/rd_dict.c
    ${FW}/fonts/reader_fonts.c
)
target_include_directories(rd_book_core PUBLIC ${FW}/book ${FW}/fonts)
target_link_libraries(rd_book_core PUBLIC rd_cover_core rd_miniz rd_epdiy_host m)
# The generated font tables are large; their translation unit doesn't need sanitizers.
set_source_files_properties(${FW}/fonts/reader_fonts.c PROPERTIES COMPILE_OPTIONS "-fno-sanitize=all;-O1")
# Glyphs unpacked once (main/fonts/rd_font_cache.c): the layout draws text through it.
target_sources(rd_book_core PRIVATE ${FW}/fonts/rd_font_cache.c)

# Test EPUBs, generated (fictional text) at build time.
set(EPUBS ${CMAKE_CURRENT_BINARY_DIR}/epubs)
add_custom_command(
    OUTPUT ${EPUBS}/basic.epub
    COMMAND ${Python3_EXECUTABLE} -I ${REPO}/tools/make_test_epubs.py ${EPUBS}
    DEPENDS ${REPO}/tools/make_test_epubs.py
    COMMENT "Generating test EPUBs")
add_custom_target(rd_test_epubs ALL DEPENDS ${EPUBS}/basic.epub)

# Test dictionaries (made-up definitions) for test_dict, next to the EPUBs.
set(DICTS ${CMAKE_CURRENT_BINARY_DIR}/dicts)
add_custom_command(
    OUTPUT ${DICTS}/stamp
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/make_test_dicts.py ${DICTS}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/make_test_dicts.py ${REPO}/tools/make_dict.py
    COMMENT "Generating test dictionaries")
add_custom_target(rd_test_dicts ALL DEPENDS ${DICTS}/stamp)

add_library(rd_book_testutil STATIC testutil.c)
target_link_libraries(rd_book_testutil PUBLIC rd_book_core PNG::PNG)

foreach(t convert positions layout render hyph pace reading bookinfo wordhit dict)
    add_executable(test_book_${t} test_${t}.c)
    target_link_libraries(test_book_${t} PRIVATE rd_book_testutil)
    add_dependencies(test_book_${t} rd_test_epubs rd_test_dicts)
    add_test(NAME book_${t} COMMAND test_book_${t} ${EPUBS} ${CMAKE_CURRENT_BINARY_DIR}/work-${t})
endforeach()
set_tests_properties(book_render PROPERTIES ENVIRONMENT "RD_RENDER_DIR=${CMAKE_CURRENT_BINARY_DIR}/render")

add_executable(test_book_real test_real.c)
target_link_libraries(test_book_real PRIVATE rd_book_testutil)
if(RD_REAL_EPUB)
    add_test(NAME book_real COMMAND test_book_real ${RD_REAL_EPUB} ${CMAKE_CURRENT_BINARY_DIR}/work-real
                                    ${CMAKE_CURRENT_BINARY_DIR}/render-real)
endif()

# The reading screen (main/ui/ui_reader.c) compiled into its test with stand-ins for the board,
# network, settings and other screens (reader_host/ holds the few ESP-IDF headers it names).
add_executable(test_book_reader_ui test_reader_ui.c)
target_include_directories(test_book_reader_ui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/reader_host
    ${FW}/ui ${FW}/board ${FW}/app ${FW}/abs ${FW}/sync ${FW}/net ${FW}/storage)
target_link_libraries(test_book_reader_ui PRIVATE rd_book_testutil)
add_dependencies(test_book_reader_ui rd_test_epubs)
add_test(NAME book_reader_ui COMMAND test_book_reader_ui ${EPUBS} ${CMAKE_CURRENT_BINARY_DIR}/work-reader-ui)
