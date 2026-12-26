# Power policies (main/board/button_idle.c, batt_filter.c, touch_idle.c; main/net/rd_wifi_backoff.c;
# main/ui/ui_tick.h):
# pure C, built here with ASan/UBSan.
add_library(rd_power_core STATIC
    ${FW}/board/button_idle.c ${FW}/board/batt_filter.c ${FW}/board/touch_idle.c
    ${FW}/net/rd_wifi_backoff.c)
target_include_directories(rd_power_core PUBLIC ${FW}/board ${FW}/net)

add_executable(test_power test_power.c)
target_include_directories(test_power PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync ${FW}/ui)
target_link_libraries(test_power PRIVATE rd_power_core)
add_test(NAME power COMMAND test_power)
