cmake_minimum_required(VERSION 3.16)

project(blade_batch_solver LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)

add_library(blade_core STATIC
  src/blade_solver.cpp
  src/batch_format.cpp
)
target_include_directories(blade_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(blade_core PRIVATE -O3 -DNDEBUG -fno-math-errno -march=native)
endif()

add_executable(blade_batch src/main.cpp)
target_link_libraries(blade_batch PRIVATE blade_core Threads::Threads)

add_executable(blade_make_batch tools/make_batch.cpp)
target_link_libraries(blade_make_batch PRIVATE blade_core)

enable_testing()
add_executable(blade_tests tests/test_solver.cpp)
target_link_libraries(blade_tests PRIVATE blade_core Threads::Threads)
add_test(NAME blade_unit_tests COMMAND blade_tests)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(blade_batch PRIVATE -O3 -DNDEBUG -fno-math-errno -march=native)
  target_compile_options(blade_make_batch PRIVATE -O3 -DNDEBUG -fno-math-errno -march=native)
  target_compile_options(blade_tests PRIVATE -O2 -g -Wall -Wextra)
endif()
