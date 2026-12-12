cmake_minimum_required(VERSION 3.16)
project(railrect LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-O2)
endif()

add_library(railrect_core STATIC
  src/codec.cpp
  src/stream_parser.cpp
  src/rectifier.cpp
  src/output.cpp
)
target_include_directories(railrect_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_executable(rail_rectify src/cli.cpp)
target_link_libraries(rail_rectify PRIVATE railrect_core)

enable_testing()
find_package(GTest REQUIRED)
add_executable(rail_tests
  tests/test_codec.cpp
  tests/test_parser.cpp
  tests/test_rectifier.cpp
)
target_link_libraries(rail_tests PRIVATE
  railrect_core
  GTest::gtest
  GTest::gtest_main
)
include(GoogleTest)
gtest_discover_tests(rail_tests)
