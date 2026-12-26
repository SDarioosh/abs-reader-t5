# rd_wifi.c against a model of the ESP-IDF Wi-Fi driver (fake/; its rules are in
# fake/fake_wifi.h): which saved network it joins, what happens when a try fails, the radio
# and the power locks afterwards. Each test runs in its own process (wifi_test.h), so
# rd_wifi.c's statics start fresh.
add_library(rd_wifi_fake STATIC
    ${FW}/net/rd_wifi.c ${FW}/net/rd_wifi_backoff.c fake/fake_idf.c)
target_include_directories(rd_wifi_fake PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/fake ${FW}/net ${FW}/abs ${FW}/board)

# test_wifi: which saved network a connection joins (the dictionary-download report).
# test_wifi_core: the radio's life cycle, trials, errors, power save, link drops.
# test_wifi_callers: the timeouts and patterns of rd_net.c's jobs.
foreach(t wifi wifi_core wifi_callers)
    add_executable(test_${t} test_${t}.c)
    target_include_directories(test_${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
    target_link_libraries(test_${t} PRIVATE rd_wifi_fake)
    add_test(NAME ${t} COMMAND test_${t})
endforeach()

# The network list (config.json's "wifi", the reader's own list, the merge), with and
# without the radio behind it.
add_executable(test_wifilist test_wifilist.c ${FW}/abs/rd_config.c)
target_include_directories(test_wifilist PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_link_libraries(test_wifilist PRIVATE cjson m)
target_include_directories(test_wifilist PRIVATE ${FW}/abs ${FW}/net)
add_test(NAME wifilist COMMAND test_wifilist)

add_executable(test_wifilist_radio test_wifilist.c ${FW}/abs/rd_config.c)
target_compile_definitions(test_wifilist_radio PRIVATE WITH_FAKE_DRIVER)
target_include_directories(test_wifilist_radio PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync
    ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(test_wifilist_radio PRIVATE rd_wifi_fake cjson m)
add_test(NAME wifilist_radio COMMAND test_wifilist_radio)
