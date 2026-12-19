# Setting the reader up from a phone (main/net/rd_setup_form.c) and the vendored QR encoder
# the setup screen draws with (components/qrcodegen): pure C, built here with ASan/UBSan.

add_library(rd_setup_core STATIC ${FW}/net/rd_setup_form.c ${COMP}/qrcodegen/qrcodegen.c)
target_include_directories(rd_setup_core PUBLIC ${FW}/net ${COMP}/qrcodegen)
set_source_files_properties(${COMP}/qrcodegen/qrcodegen.c PROPERTIES COMPILE_OPTIONS "-w")

add_executable(test_setup_form test_setup_form.c)
target_include_directories(test_setup_form PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_link_libraries(test_setup_form PRIVATE rd_setup_core)
add_test(NAME setup_form COMMAND test_setup_form)
