cmake_minimum_required(VERSION 3.16)
project(soil_carbon_diagnostic LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(soil_core
  src/json.cpp
  src/io.cpp
  src/stats.cpp
  src/diagnostic.cpp
  src/output.cpp
)
target_include_directories(soil_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(soil_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(soil_carbon_diagnostic src/main.cpp)
target_link_libraries(soil_carbon_diagnostic PRIVATE soil_core)
target_compile_options(soil_carbon_diagnostic PRIVATE -Wall -Wextra -Wpedantic)

# A short compatibility name is useful in scripts.
add_executable(soil-carbon src/main.cpp)
target_link_libraries(soil-carbon PRIVATE soil_core)
target_compile_options(soil-carbon PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_test(NAME soil_selftest COMMAND soil_carbon_diagnostic --selftest)

