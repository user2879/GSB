cmake_minimum_required(VERSION 3.16)
project(wsstat CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(wscore
  src/engine.cpp
  src/expected.cpp
  src/generator.cpp)
target_include_directories(wscore PUBLIC src)

add_executable(wsstat src/main.cpp)
target_link_libraries(wsstat PRIVATE wscore)

add_executable(wsgen src/gen_main.cpp)
target_link_libraries(wsgen PRIVATE wscore)

find_package(GTest REQUIRED)
enable_testing()
add_executable(ws_tests
  tests/stats_test.cpp
  tests/engine_test.cpp)
target_link_libraries(ws_tests PRIVATE wscore GTest::gtest GTest::gtest_main)
include(GoogleTest)
gtest_discover_tests(ws_tests)
