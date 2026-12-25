# rd_wifi.c against a model of the ESP-IDF Wi-Fi driver (fake/; its rules are in
# fake/fake_wifi.h): which saved network it joins, what happens when a try fails, the radio
# and the power locks afterwards. Each test runs in its own process (wifi_test.h), so
# rd_wifi.c's statics start fresh.
add_library(rd_wifi_fake STATIC
    ${FW}/net/rd_wifi.c ${FW}/net/rd_wifi_backoff.c fake/fake_idf.c)
target_include_directories(rd_wifi_fake PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/fake ${FW}/net ${FW}/abs ${FW}/board)

add_executable(test_wifi test_wifi.c)
target_include_directories(test_wifi PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_link_libraries(test_wifi PRIVATE rd_wifi_fake)
add_test(NAME wifi COMMAND test_wifi)
