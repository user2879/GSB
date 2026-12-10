cmake_minimum_required(VERSION 3.16)
project(seedlab_kernel LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(seedlab_core STATIC
  src/parser.cpp
  src/stats.cpp
  src/kernel.cpp
  src/metrics.cpp
  src/output.cpp
)
target_include_directories(seedlab_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_options(seedlab_core PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)

add_executable(seedlab-kernel src/main.cpp)
target_link_libraries(seedlab-kernel PRIVATE seedlab_core)
target_compile_options(seedlab-kernel PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)

find_package(GTest QUIET)
if(GTest_FOUND)
  add_executable(seedlab_tests
    tests/test_parser.cpp
    tests/test_kernel.cpp
    tests/test_metrics.cpp
  )
  target_link_libraries(seedlab_tests PRIVATE seedlab_core GTest::gtest_main)
  target_compile_options(seedlab_tests PRIVATE -Wall -Wextra -Wpedantic)
  enable_testing()
  add_test(NAME seedlab_unit COMMAND seedlab_tests)
else()
  message(WARNING "GoogleTest CMake package not found; unit tests are not configured")
endif()
