cmake_minimum_required(VERSION 3.14)
project(kb_review CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

find_package(Threads REQUIRED)

add_library(kb_core STATIC
  src/kb/stats.cpp
  src/kb/parse.cpp
  src/kb/engine.cpp
  src/kb/report.cpp
  src/kb/generator.cpp
)
target_include_directories(kb_core PUBLIC src)
target_link_libraries(kb_core PUBLIC Threads::Threads)

add_executable(kb_review src/cli/kb_review_main.cpp)
target_link_libraries(kb_review PRIVATE kb_core)

add_executable(kb_gen src/cli/kb_gen_main.cpp)
target_link_libraries(kb_gen PRIVATE kb_core)

enable_testing()
find_package(GTest CONFIG REQUIRED)

add_executable(kb_tests
  tests/test_stats.cpp
  tests/test_parse.cpp
  tests/test_engine.cpp
  tests/test_invariants.cpp
  tests/test_acceptance.cpp
)
target_link_libraries(kb_tests PRIVATE kb_core GTest::gtest GTest::gtest_main)
add_test(NAME kb_tests COMMAND kb_tests)
