cmake_minimum_required(VERSION 3.16)

project(gsb_dispatch_kernel VERSION 1.0.0 LANGUAGES CXX)

include(CTest)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GSB_BUILD_TESTS "Build GoogleTest unit tests when available" ON)

add_library(gsb_core
    src/kernel.cpp
    src/io.cpp
    src/results.cpp
    src/tag_index.cpp
    src/pipeline.cpp
)
target_include_directories(gsb_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(gsb_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(gsbk src/main.cpp)
target_link_libraries(gsbk PRIVATE gsb_core)
target_compile_options(gsbk PRIVATE -Wall -Wextra -Wpedantic)

if(GSB_BUILD_TESTS)
    find_package(GTest QUIET)
    if(GTest_FOUND)
        include(GoogleTest)
        add_executable(gsb_tests tests/test_kernel.cpp)
        target_link_libraries(gsb_tests PRIVATE gsb_core GTest::gtest_main pthread)
        target_compile_options(gsb_tests PRIVATE -Wall -Wextra -Wpedantic)
        gtest_discover_tests(gsb_tests)
    endif()

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(
            NAME gsb_end_to_end_acceptance
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tools/acceptance.py
                    --gsbk $<TARGET_FILE:gsbk>
                    --instructions 20000
                    --channels 16
                    --report ${CMAKE_CURRENT_BINARY_DIR}/acceptance-report.json
        )
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS gsbk RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
