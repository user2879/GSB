cmake_minimum_required(VERSION 3.16)
project(specfmt VERSION 1.0.0 LANGUAGES CXX)

find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(specfmt_core
  src/format.cpp
  src/utf8.cpp
  src/engine.cpp
)
target_include_directories(specfmt_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(specfmt_core PUBLIC Threads::Threads)
target_compile_options(specfmt_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(specfmt src/main.cpp)
target_link_libraries(specfmt PRIVATE specfmt_core)
target_compile_options(specfmt PRIVATE -Wall -Wextra -Wpedantic)

add_executable(specfmt_gen src/gen_main.cpp)
target_link_libraries(specfmt_gen PRIVATE specfmt_core)
target_compile_options(specfmt_gen PRIVATE -Wall -Wextra -Wpedantic)

add_executable(specfmt_tests tests/test_main.cpp)
target_link_libraries(specfmt_tests PRIVATE specfmt_core)
target_compile_options(specfmt_tests PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_test(NAME specfmt_tests COMMAND specfmt_tests)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_custom_target(acceptance
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tools/acceptance.py
            --build-dir ${CMAKE_BINARY_DIR} --skip-build
    DEPENDS specfmt specfmt_gen specfmt_tests
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    USES_TERMINAL
    COMMENT "Run functional, split-input, resource and latency acceptance checks"
  )
endif()

install(TARGETS specfmt specfmt_gen RUNTIME DESTINATION bin)
