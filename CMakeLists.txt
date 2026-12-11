cmake_minimum_required(VERSION 3.16)
project(mycology_batch LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MYCOLOGY_BUILD_TESTS "Build unit tests" ON)
option(MYCOLOGY_NATIVE "Enable host-specific optimization" OFF)

add_library(myco_core
  src/metric.cpp
  src/image_analyzer.cpp
  src/batch_format.cpp
  src/pipeline.cpp
)
target_include_directories(myco_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(myco_core PRIVATE -Wall -Wextra -Wpedantic)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(myco_core PRIVATE
    $<$<CONFIG:Release>:-O3>
    $<$<CONFIG:Release>:-DNDEBUG>
    $<$<CONFIG:Release>:-fno-math-errno>
  )
  if(MYCOLOGY_NATIVE)
    target_compile_options(myco_core PRIVATE $<$<CONFIG:Release>:-march=native>)
  endif()
endif()

add_executable(myco_batch src/main.cpp)
target_link_libraries(myco_batch PRIVATE myco_core)
target_compile_options(myco_batch PRIVATE -Wall -Wextra -Wpedantic)

if(MYCOLOGY_BUILD_TESTS)
  find_package(GTest REQUIRED)
  enable_testing()
  add_executable(myco_tests tests/test_engine.cpp)
  target_link_libraries(myco_tests PRIVATE myco_core GTest::gtest GTest::gtest_main)
  target_compile_options(myco_tests PRIVATE -Wall -Wextra -Wpedantic)
  include(GoogleTest)
  gtest_discover_tests(myco_tests)
endif()
