cmake_minimum_required(VERSION 3.16)
project(gsb LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(OpenMP REQUIRED)

add_library(gsb_core STATIC
    src/io.cpp
    src/kernel.cpp
    src/partition.cpp
    src/reference.cpp
    src/generator.cpp
    src/verifier.cpp
    src/memstats.cpp
)
target_include_directories(gsb_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(gsb_core PUBLIC OpenMP::OpenMP_CXX)

# Optional AVX2 + FMA fast path. The scalar template is a complete fallback,
# so the build works on any x86_64/aarch64 compiler.
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag("-mavx2 -mfma" GSB_HAS_AVX2)
if(GSB_HAS_AVX2)
    target_compile_definitions(gsb_core PUBLIC GSB_USE_AVX2=1)
    target_compile_options(gsb_core PUBLIC -mavx2 -mfma)
    message(STATUS "GSB: AVX2/FMA tile path enabled")
endif()

target_compile_options(gsb_core PRIVATE -O3 -Wall -Wextra)

add_executable(gsb src/main.cpp)
target_link_libraries(gsb PRIVATE gsb_core)
target_compile_options(gsb PRIVATE -O3 -Wall -Wextra)

enable_testing()
add_subdirectory(tests)
