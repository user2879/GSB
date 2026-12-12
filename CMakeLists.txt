cmake_minimum_required(VERSION 3.16)

project(cosmic_rate LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-O2 -Wall -Wextra -Wpedantic)
endif()

add_library(cosmic_core
  src/text.cpp
  src/analyzer.cpp
)
target_include_directories(cosmic_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(cosmic_rate src/main.cpp)
target_link_libraries(cosmic_rate PRIVATE cosmic_core)

enable_testing()
find_package(GTest QUIET)
if(GTest_FOUND)
  add_executable(cosmic_tests tests/test_core.cpp)
  target_link_libraries(cosmic_tests PRIVATE cosmic_core GTest::gtest GTest::gtest_main)
  include(GoogleTest)
  gtest_discover_tests(cosmic_tests)
endif()

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(
    NAME ledger_acceptance
    COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/verify.py
            --binary $<TARGET_FILE:cosmic_rate>
            --work ${CMAKE_CURRENT_BINARY_DIR}/acceptance-work
            --events 20000
            --windows 180
  )
endif()
