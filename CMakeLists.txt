cmake_minimum_required(VERSION 3.16)
project(stageflow LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(STAGEFLOW_BUILD_TESTS "Build GoogleTest unit tests" ON)

add_compile_options(-Wall -Wextra -Wpedantic)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-O3)
endif()

add_library(stageflow_core STATIC
  src/wire.cpp
  src/rectifier.cpp
  src/output.cpp
)
target_include_directories(stageflow_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_executable(stageflow src/cli.cpp)
target_link_libraries(stageflow PRIVATE stageflow_core)

include(CheckIPOSupported)
check_ipo_supported(RESULT STAGEFLOW_IPO_SUPPORTED OUTPUT STAGEFLOW_IPO_OUTPUT)
if(STAGEFLOW_IPO_SUPPORTED)
  set_property(TARGET stageflow_core PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
  set_property(TARGET stageflow PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

if(STAGEFLOW_BUILD_TESTS)
  enable_testing()
  find_package(GTest REQUIRED)
  add_executable(stageflow_tests
    tests/test_wire.cpp
    tests/test_rectifier.cpp
  )
  target_link_libraries(stageflow_tests PRIVATE
    stageflow_core
    GTest::gtest
    GTest::gtest_main
  )
  if(STAGEFLOW_IPO_SUPPORTED)
    set_property(TARGET stageflow_tests PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
  endif()
  include(GoogleTest)
  gtest_discover_tests(stageflow_tests)
endif()
