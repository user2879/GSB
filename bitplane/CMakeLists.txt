cmake_minimum_required(VERSION 3.16)
project(bitplane_convert LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Wpedantic)

add_library(bitplane
  src/convert.cc
  src/descriptor.cc
  src/encoding.cc)
target_include_directories(bitplane PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(bpc_cli tools/bpc_cli.cc)
target_link_libraries(bpc_cli PRIVATE bitplane)

add_executable(bpc_bench tools/bpc_bench.cc)
target_link_libraries(bpc_bench PRIVATE bitplane)

enable_testing()
find_package(GTest REQUIRED)
include(GoogleTest)

add_executable(bitplane_tests
  tests/test_descriptor.cc
  tests/test_convert.cc
  tests/test_performance.cc)
target_link_libraries(bitplane_tests PRIVATE
  bitplane GTest::gtest GTest::gtest_main)
gtest_discover_tests(bitplane_tests)
