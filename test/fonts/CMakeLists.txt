# Glyphs unpacked once (main/fonts/rd_font_cache.c): every reader and UI font draws the same
# pixels through the cache as epdiy does from the compressed font; memory stays within the
# budget; out of memory it draws with the original. Prints a page's draw time both ways.
add_executable(test_font_cache test_font_cache.c)
target_include_directories(test_font_cache PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_link_libraries(test_font_cache PRIVATE rd_ui_host rd_book_core)
add_test(NAME font_cache COMMAND test_font_cache)
