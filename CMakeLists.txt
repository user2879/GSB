cmake_minimum_required(VERSION 3.16)

project(rsdiag VERSION 1.0.0 LANGUAGES CXX)

option(RSDIAG_BUILD_TESTS "Build GoogleTest based tests" ON)
option(RSDIAG_ENABLE_SANITIZERS "Enable address/undefined sanitizers" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rsdiag_core
  src/json.cpp
  src/stats.cpp
  src/diagnostic.cpp
  src/io.cpp
)
target_include_directories(rsdiag_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(rsdiag_core PRIVATE -Wall -Wextra -Wpedantic)

if(RSDIAG_ENABLE_SANITIZERS)
  target_compile_options(rsdiag_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(rsdiag_core PUBLIC -fsanitize=address,undefined)
endif()

add_executable(rsdiag src/main.cpp)
target_link_libraries(rsdiag PRIVATE rsdiag_core)
target_compile_options(rsdiag PRIVATE -Wall -Wextra -Wpedantic)

include(GNUInstallDirs)
install(TARGETS rsdiag rsdiag_core
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(RSDIAG_BUILD_TESTS)
  include(FetchContent)
  find_package(GTest QUIET)
  if(NOT GTest_FOUND)
    FetchContent_Declare(
      googletest
      URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.tar.gz
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
  endif()

  enable_testing()
  add_executable(rsdiag_tests
    tests/test_diagnostic.cpp
    tests/test_json_io.cpp
  )
  target_link_libraries(rsdiag_tests PRIVATE rsdiag_core GTest::gtest GTest::gtest_main)
  target_compile_options(rsdiag_tests PRIVATE -Wall -Wextra -Wpedantic)
  include(GoogleTest)
  gtest_discover_tests(rsdiag_tests)
endif()

