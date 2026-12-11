cmake_minimum_required(VERSION 3.16)

project(contour_batch_kernel LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)

add_library(contour_core STATIC
  src/contour_core.cpp
)
target_include_directories(contour_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(contour_core PUBLIC Threads::Threads)

add_executable(contour_batch src/main.cpp)
target_link_libraries(contour_batch PRIVATE contour_core)

enable_testing()
add_executable(contour_tests tests/test_core.cpp)
target_link_libraries(contour_tests PRIVATE contour_core)
add_test(NAME contour_core_tests COMMAND contour_tests)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(contour_core PRIVATE -O3 -DNDEBUG -fno-math-errno -march=native -Wall -Wextra)
  target_compile_options(contour_batch PRIVATE -O3 -DNDEBUG -fno-math-errno -march=native -Wall -Wextra)
  target_compile_options(contour_tests PRIVATE -O2 -g -Wall -Wextra)
endif()
