cmake_minimum_required(VERSION 3.16)
project(bike_dispatch LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-O2 -Wall -Wextra)

add_executable(bike_dispatch
  src/main.cpp
  src/engine.cpp
  src/io.cpp
)
target_include_directories(bike_dispatch PRIVATE src)

add_executable(refgen
  tools/refgen.cpp
)
target_include_directories(refgen PRIVATE src)
target_compile_options(refgen PRIVATE -O2)

enable_testing()
add_subdirectory(tests)
