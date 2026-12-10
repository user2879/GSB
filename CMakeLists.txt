cmake_minimum_required(VERSION 3.16)
project(fold_recode LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(foldrecode_core STATIC
  src/json.cpp
  src/recode.cpp
  src/batch.cpp
  src/report.cpp
)
target_include_directories(foldrecode_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(foldrecode_core PUBLIC Threads::Threads)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(foldrecode_core PRIVATE -O3 -Wall -Wextra -Wpedantic)
endif()

add_executable(fold_recode src/main.cpp)
target_link_libraries(fold_recode PRIVATE foldrecode_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(fold_recode PRIVATE -O3 -Wall -Wextra -Wpedantic)
endif()

include(CTest)
find_package(GTest QUIET)
if(GTest_FOUND)
  add_executable(fold_recode_tests tests/test_recode.cpp)
  target_link_libraries(fold_recode_tests PRIVATE foldrecode_core GTest::gtest GTest::gtest_main)
  add_test(NAME fold_recode_tests COMMAND fold_recode_tests)
else()
  message(STATUS "GoogleTest not found: fold_recode_tests target skipped")
endif()
