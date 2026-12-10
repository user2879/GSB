cmake_minimum_required(VERSION 3.16)

project(gage_rr LANGUAGES CXX)

option(GAGE_RR_BUILD_TESTS "Build unit tests" ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gage_rr_core
    src/gage_rr.cpp
)
target_include_directories(gage_rr_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(gage_rr_core PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
)

add_executable(gage_rr src/main.cpp)
target_link_libraries(gage_rr PRIVATE gage_rr_core)
target_compile_options(gage_rr PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
)

# A stable, descriptive alias for scripts that use the long form.
add_executable(gage_rr_cli src/main.cpp)
target_link_libraries(gage_rr_cli PRIVATE gage_rr_core)
set_target_properties(gage_rr_cli PROPERTIES OUTPUT_NAME gage-rr)

include(CTest)
if(BUILD_TESTING AND GAGE_RR_BUILD_TESTS)
    find_package(GTest QUIET)
    if(GTest_FOUND)
        add_executable(gage_rr_tests tests/test_gage_rr.cpp)
        target_link_libraries(gage_rr_tests PRIVATE gage_rr_core GTest::gtest GTest::gtest_main)
        target_compile_options(gage_rr_tests PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
        )
        add_test(NAME gage_rr_unit COMMAND gage_rr_tests)
        add_test(NAME gage_rr_cli_help COMMAND gage_rr --help)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(
                NAME gage_rr_acceptance
                COMMAND ${Python3_EXECUTABLE}
                        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/acceptance.py
                        --binary $<TARGET_FILE:gage_rr>
                        --out-dir ${CMAKE_CURRENT_BINARY_DIR}/acceptance
            )
            set_tests_properties(gage_rr_acceptance PROPERTIES
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                TIMEOUT 60
            )
        endif()
    else()
        message(STATUS "GoogleTest not found; unit tests are not configured")
    endif()
endif()
