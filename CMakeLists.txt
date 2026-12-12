cmake_minimum_required(VERSION 3.16)
project(astro_rectifier LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_compile_options(-Wall -Wextra -Wpedantic -Wshadow)

add_library(astro_core STATIC
  src/codec.cpp
  src/rectifier.cpp
  src/stream_parser.cpp
)
target_include_directories(astro_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(astro_rectify src/cli_rectify.cpp)
target_link_libraries(astro_rectify PRIVATE astro_core)

add_executable(astro_gen src/generator.cpp)
target_link_libraries(astro_gen PRIVATE astro_core)

enable_testing()
find_package(GTest REQUIRED)

add_executable(astro_tests
  tests/test_codec.cpp
  tests/test_rectifier.cpp
  tests/test_stream.cpp
  tests/test_midstream.cpp
)
target_link_libraries(astro_tests PRIVATE astro_core GTest::gtest GTest::gtest_main)
gtest_discover_tests(astro_tests)
