cmake_minimum_required(VERSION 3.16)
project(acoustic_archive LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-O2 -DNDEBUG)
endif()

add_library(acoustic_core
  src/common.cpp
  src/parse.cpp
  src/report.cpp
  src/engine.cpp
)
target_include_directories(acoustic_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_executable(acoustic_archive src/main.cpp)
target_link_libraries(acoustic_archive PRIVATE acoustic_core)

enable_testing()
add_executable(acoustic_tests tests/test_core.cpp)
target_link_libraries(acoustic_tests PRIVATE acoustic_core)
add_test(NAME acoustic_core_tests COMMAND acoustic_tests)

install(TARGETS acoustic_archive acoustic_core DESTINATION bin)
