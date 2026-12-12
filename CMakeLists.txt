cmake_minimum_required(VERSION 3.16)
project(knn_inspection LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra -Wno-unused-parameter -O3)
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag("-mavx2" HAVE_AVX2)
if(HAVE_AVX2)
  add_compile_options(-mavx2 -msse4.2)
endif()

find_package(Threads REQUIRED)

add_library(knn_common STATIC
  src/common.cpp
  src/distance.cpp
  src/dataset.cpp
)
target_link_libraries(knn_common PUBLIC Threads::Threads)

add_executable(generate_data src/generate_data.cpp)
target_link_libraries(generate_data PRIVATE knn_common)

add_executable(build_truth src/build_truth.cpp)
target_link_libraries(build_truth PRIVATE knn_common)

add_executable(knn_search src/knn_search.cpp)
target_link_libraries(knn_search PRIVATE knn_common)

add_executable(verify src/verify.cpp)
target_link_libraries(verify PRIVATE knn_common)
