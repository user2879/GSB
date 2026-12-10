cmake_minimum_required(VERSION 3.16)
project(bridge_conversion_kernel LANGUAGES CXX)

find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(bridge_core STATIC
  src/batch_loader.cpp
  src/config.cpp
  src/engine.cpp
  src/fast_io.cpp
  src/grid.cpp
  src/json.cpp
  src/report.cpp
  src/resource.cpp
  src/table.cpp
  src/text.cpp
)
target_include_directories(bridge_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(bridge_core PUBLIC Threads::Threads)
target_compile_options(bridge_core PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -DNDEBUG>
)

add_executable(bridge-kernel src/main.cpp)
target_link_libraries(bridge-kernel PRIVATE bridge_core)
target_compile_options(bridge-kernel PRIVATE
  -Wall -Wextra -Wpedantic
  $<$<CONFIG:Release>:-O3 -DNDEBUG>
)

find_package(GTest CONFIG QUIET)
if(NOT GTest_FOUND)
  find_package(GTest QUIET)
endif()
if(GTest_FOUND)
  enable_testing()
  add_executable(bridge_tests
    tests/test_engine.cpp
    tests/test_grid.cpp
    tests/test_report.cpp
    tests/test_table.cpp
    tests/test_scope.cpp
  )
  target_link_libraries(bridge_tests PRIVATE
    bridge_core
    GTest::gtest
    GTest::gtest_main
  )
  target_compile_options(bridge_tests PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME bridge_unit COMMAND bridge_tests)
else()
  message(WARNING "GoogleTest not found; unit tests are not configured")
endif()
