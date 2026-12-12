cmake_minimum_required(VERSION 3.16)
project(reef_diag LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(reef_diag src/reef_diag.cpp)
target_compile_options(reef_diag PRIVATE -O2 -Wall -Wextra -Wpedantic)

install(TARGETS reef_diag RUNTIME DESTINATION bin)

enable_testing()
add_test(NAME smoke_synthetic
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_smoke.sh
                 $<TARGET_FILE:reef_diag>
                 ${CMAKE_CURRENT_BINARY_DIR}/smoke)
