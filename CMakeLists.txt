cmake_minimum_required(VERSION 3.16)
project(gsb LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_BUILD_TESTS "Build GoogleTest unit tests" ON)
option(GSB_ENABLE_LTO "Enable link-time optimization when supported" ON)

add_library(gsb_core STATIC
  src/json.cpp
  src/wire.cpp
  src/path.cpp
  src/raster.cpp
  src/reference.cpp
  src/kernel.cpp
  src/generator.cpp
)
target_include_directories(gsb_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(gsb_core PRIVATE -Wall -Wextra -Wpedantic)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(gsb_core PRIVATE -O3)
  target_compile_definitions(gsb_core PRIVATE _FILE_OFFSET_BITS=64)
endif()

add_executable(gsb src/main.cpp)
target_link_libraries(gsb PRIVATE gsb_core)
target_compile_options(gsb PRIVATE -Wall -Wextra -Wpedantic)

if(GSB_ENABLE_LTO)
  include(CheckIPOSupported)
  check_ipo_supported(RESULT GSB_IPO_SUPPORTED OUTPUT GSB_IPO_OUTPUT)
  if(GSB_IPO_SUPPORTED)
    set_property(TARGET gsb_core PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    set_property(TARGET gsb PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
  endif()
endif()

if(GSB_BUILD_TESTS)
  enable_testing()
  find_package(GTest REQUIRED)
  add_executable(gsb_tests
    tests/test_wire.cpp
    tests/test_path.cpp
    tests/test_kernel.cpp
  )
  target_link_libraries(gsb_tests PRIVATE gsb_core GTest::gtest GTest::gtest_main)
  target_compile_options(gsb_tests PRIVATE -Wall -Wextra -Wpedantic)
  include(GoogleTest)
  gtest_discover_tests(gsb_tests)
endif()
