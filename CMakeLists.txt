cmake_minimum_required(VERSION 3.16)

project(gsb_report LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-O2 -Wall -Wextra -Wpedantic)
endif()

add_executable(gsb_report
  src/main.cpp
  src/options.cpp
  src/input.cpp
  src/analyzer.cpp
  src/report.cpp
)

target_include_directories(gsb_report PRIVATE src)

enable_testing()
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(
    NAME synthetic_acceptance
    COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/synthetic_check.py
            $<TARGET_FILE:gsb_report>
            ${CMAKE_CURRENT_BINARY_DIR}/synthetic
  )
endif()
