# The library screens (main/ui/ui_library.c): the Reading list, On this reader, Search and the
# Continue reading panel, built against host stand-ins for ESP-IDF (stubs/), the drawing and the
# screens they open (test_library.c records taps, pages and what each would open). The card is
# a books folder in the build directory with real meta.json and progress.json files.
add_executable(test_ui_library test_library.c ${FW}/ui/ui_library.c ${FW}/ui/ui_detail.c ${FW}/ui/ui_cover.c)
target_include_directories(test_ui_library BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stubs)
target_include_directories(test_ui_library PRIVATE ${FW}/app ${FW}/storage ${FW}/board ${FW}/net
                           ${FW}/ui ${FW}/cover ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_link_libraries(test_ui_library PRIVATE rd_ui_host rd_sync_core cjson)
add_test(NAME ui_library COMMAND test_ui_library ${CMAKE_CURRENT_BINARY_DIR}/work)
# What the screens say: gfx's text calls go through the test first.
set(wrapped gfx_text gfx_text_fit gfx_wrap gfx_image4)
if(APPLE)
    # Apple's linker has no --wrap: rename the calls in the screens' sources instead.
    foreach(f ${wrapped})
        set_property(SOURCE ${FW}/ui/ui_library.c ${FW}/ui/ui_detail.c ${FW}/ui/ui_cover.c
                     APPEND PROPERTY COMPILE_DEFINITIONS ${f}=__wrap_${f})
        set_property(SOURCE test_library.c APPEND PROPERTY COMPILE_DEFINITIONS __real_${f}=${f})
    endforeach()
else()
    foreach(f ${wrapped})
        target_link_options(test_ui_library PRIVATE -Wl,--wrap=${f})
    endforeach()
endif()
