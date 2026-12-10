cmake_minimum_required(VERSION 3.16)

project(diffraction_filter LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)

add_library(diffraction_core STATIC
  src/json.cpp
  src/io.cpp
  src/model.cpp
  src/scorer.cpp
)
target_include_directories(diffraction_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(diffraction_core PUBLIC Threads::Threads)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(diffraction_core PRIVATE -O3 -DNDEBUG -fno-math-errno -Wall -Wextra)
endif()

add_executable(diffraction_filter src/main.cpp)
target_link_libraries(diffraction_filter PRIVATE diffraction_core)

add_executable(diffraction_reference src/reference_main.cpp)
target_link_libraries(diffraction_reference PRIVATE diffraction_core)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(diffraction_filter PRIVATE -O3 -DNDEBUG -fno-math-errno -Wall -Wextra)
  target_compile_options(diffraction_reference PRIVATE -O3 -DNDEBUG -fno-math-errno -Wall -Wextra)
endif()

enable_testing()
add_executable(diffraction_tests tests/test_filter.cpp)
target_link_libraries(diffraction_tests PRIVATE diffraction_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(diffraction_tests PRIVATE -O2 -g -Wall -Wextra)
endif()
add_test(NAME diffraction_unit_tests COMMAND diffraction_tests)
