add_executable(test_gsb test_gsb.cpp)
target_link_libraries(test_gsb PRIVATE gsb_core)
target_compile_options(test_gsb PRIVATE -O2 -Wall -Wextra)
add_test(NAME gsb_unit COMMAND test_gsb)
