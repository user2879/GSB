cmake_minimum_required(VERSION 3.16)
project(reed_kernel LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(reed_core STATIC
  src/batch.cpp
)
target_include_directories(reed_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(reed_core PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -DNDEBUG>
)

add_executable(reed_cli src/main.cpp)
target_link_libraries(reed_cli PRIVATE reed_core)
target_compile_options(reed_cli PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -DNDEBUG>
)

find_package(GTest CONFIG QUIET)
if(NOT GTest_FOUND)
  find_package(GTest REQUIRED)
endif()

enable_testing()
add_executable(reed_tests
  tests/test_canonical.cpp
  tests/test_batch.cpp
)
target_link_libraries(reed_tests PRIVATE
  reed_core
  GTest::gtest
  GTest::gtest_main
  pthread
)
target_compile_options(reed_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME reed_tests COMMAND reed_tests)
