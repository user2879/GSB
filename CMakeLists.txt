cmake_minimum_required(VERSION 3.16)
project(pigment_eval CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_compile_options(-Wall -Wextra -Wpedantic -Wno-unused-parameter)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  add_compile_options(-O2)
endif()

add_library(pigment_core STATIC
  src/core.cpp
)
target_include_directories(pigment_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_executable(pigment_eval src/main.cpp)
target_link_libraries(pigment_eval PRIVATE pigment_core)

add_executable(pigment_tests tests/test_core.cpp)
target_link_libraries(pigment_tests PRIVATE pigment_core)

enable_testing()
add_test(NAME pigment_core_tests COMMAND pigment_tests)
