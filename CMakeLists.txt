cmake_minimum_required(VERSION 3.16)
project(rainfall_online LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_compile_options(-Wall -Wextra)

add_library(rainfall_est
  src/estimator.cpp
  src/io.cpp
)
target_include_directories(rainfall_est PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(rainfall_cli src/main.cpp)
target_link_libraries(rainfall_cli PRIVATE rainfall_est)

enable_testing()

add_executable(test_unit tests/test_unit.cpp)
target_link_libraries(test_unit PRIVATE rainfall_est)
add_test(NAME unit_tests COMMAND test_unit)

add_executable(test_scenarios tests/test_scenarios.cpp)
target_link_libraries(test_scenarios PRIVATE rainfall_est)
add_test(NAME scenario_tests COMMAND test_scenarios)

add_test(
  NAME cli_smoke
  COMMAND rainfall_cli
    ${CMAKE_CURRENT_SOURCE_DIR}/examples/sample_input.txt
    --output ${CMAKE_CURRENT_BINARY_DIR}/cli_out.csv
    --summary ${CMAKE_CURRENT_BINARY_DIR}/cli_summary.txt
)
