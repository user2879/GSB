cmake_minimum_required(VERSION 3.16)

project(strain_screen LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(STRAIN_SCREEN_BUILD_TESTS "Build GoogleTest unit tests" ON)

add_library(strain_screen_core
    src/engine.cpp
    src/tsv_io.cpp
)

target_include_directories(strain_screen_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(strain_screen_core PRIVATE
    -Wall -Wextra -Wpedantic
)

add_executable(strain_screen src/main.cpp)
target_link_libraries(strain_screen PRIVATE strain_screen_core)
target_compile_options(strain_screen PRIVATE -Wall -Wextra -Wpedantic)

install(TARGETS strain_screen RUNTIME DESTINATION bin)
install(DIRECTORY include/ DESTINATION include)

if(STRAIN_SCREEN_BUILD_TESTS)
    find_package(GTest QUIET)
    if(GTest_FOUND)
        enable_testing()
        add_executable(strain_screen_tests tests/test_engine.cpp)
        target_link_libraries(strain_screen_tests
            PRIVATE
                strain_screen_core
                GTest::gtest
                GTest::gtest_main
        )
        include(GoogleTest)
        gtest_discover_tests(strain_screen_tests)
    else()
        message(WARNING "GoogleTest not found; unit tests are disabled")
    endif()
endif()

