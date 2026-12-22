# ABS client, config.json and progress sync (main/abs, main/sync, main/net/rd_http_util.c):
# pure C, built here with ASan/UBSan from the parent file.

add_library(rd_sync_core STATIC
    ${FW}/net/rd_http_util.c
    ${FW}/abs/abs_client.c
    ${FW}/abs/rd_config.c
    ${FW}/sync/rd_clock.c
    ${FW}/sync/rd_merge.c
    ${FW}/sync/rd_progress.c
    ${FW}/sync/rd_sync_engine.c
)
target_include_directories(rd_sync_core PUBLIC ${FW}/net ${FW}/abs ${FW}/sync)
target_link_libraries(rd_sync_core PUBLIC cjson m)

add_library(rd_fake_http STATIC fake_http.c)
target_link_libraries(rd_fake_http PUBLIC rd_sync_core)

foreach(t config merge progress client engine)
    add_executable(test_sync_${t} test_${t}.c)
    target_link_libraries(test_sync_${t} PRIVATE rd_sync_core rd_fake_http)
    add_test(NAME sync_${t} COMMAND test_sync_${t})
endforeach()

# Pure helpers of updates and of the card's log (main/net/rd_ota_util.c, main/app/rd_log_util.c).
add_executable(test_sync_util test_util.c ${FW}/net/rd_ota_util.c ${FW}/app/rd_log_util.c)
target_include_directories(test_sync_util PRIVATE ${FW}/net ${FW}/app)
add_test(NAME sync_util COMMAND test_sync_util)

# Live test against a real Audiobookshelf (tools/abs_live_test.c, see docs/TESTING.md).
# Not a ctest: it needs a running server.
find_package(CURL QUIET)
if(CURL_FOUND)
    add_executable(abs_live_test ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/abs_live_test.c
                                 ${CMAKE_CURRENT_SOURCE_DIR}/../host/rd_http_curl.c)
    target_include_directories(abs_live_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../host)
    target_link_libraries(abs_live_test PRIVATE rd_sync_core rd_cover_core CURL::libcurl)
    set_target_properties(abs_live_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tools)
else()
    message(STATUS "libcurl not found: tools/abs_live_test not built")
endif()
