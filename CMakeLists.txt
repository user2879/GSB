cmake_minimum_required(VERSION 3.16)

project(calbatch_archive VERSION 1.0.0 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(calbatch_core
    src/format.cpp
    src/ledger.cpp
    src/archive.cpp
    src/output.cpp
)
target_include_directories(calbatch_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(calbatch_core PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic -Wno-unused-parameter>
)

add_executable(calbatch_archive src/main.cpp)
target_link_libraries(calbatch_archive PRIVATE calbatch_core)
target_compile_options(calbatch_archive PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic -Wno-unused-parameter>
)

include(CTest)
if(BUILD_TESTING)
    add_executable(calbatch_tests tests/test_core.cpp)
    target_link_libraries(calbatch_tests PRIVATE calbatch_core)
    target_compile_options(calbatch_tests PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
    )
    add_test(NAME calbatch-core COMMAND calbatch_tests)

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(
            NAME calbatch-smoke
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tools/smoke_test.py
                    --binary $<TARGET_FILE:calbatch_archive>
                    --generator ${CMAKE_CURRENT_SOURCE_DIR}/tools/generate_corpus.py
                    --work-dir ${CMAKE_CURRENT_BINARY_DIR}/smoke-work
        )
    endif()
endif()

install(TARGETS calbatch_archive RUNTIME DESTINATION bin)
