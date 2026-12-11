cmake_minimum_required(VERSION 3.16)
project(delivery_rotation_kernel LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(DELIVERY_ENABLE_ASAN "Build with AddressSanitizer/UBSan" OFF)

add_library(delivery_core STATIC src/parser.cpp)
target_include_directories(delivery_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(delivery_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(delivery-kernel src/main.cpp)
target_link_libraries(delivery-kernel PRIVATE delivery_core)
target_compile_options(delivery-kernel PRIVATE -Wall -Wextra -Wpedantic)

if(DELIVERY_ENABLE_ASAN)
  target_compile_options(delivery_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(delivery_core PUBLIC -fsanitize=address,undefined)
  target_compile_options(delivery-kernel PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(delivery-kernel PRIVATE -fsanitize=address,undefined)
endif()

add_executable(delivery-tests tests/test_parser.cpp)
target_link_libraries(delivery-tests PRIVATE delivery_core)
target_compile_options(delivery-tests PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_test(NAME delivery-parser-tests COMMAND delivery-tests)

# A familiar `build/kernel` entry point mirrors the sibling GSB kernels while
# keeping the descriptive public binary name.
add_custom_command(TARGET delivery-kernel POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E create_symlink
          $<TARGET_FILE_NAME:delivery-kernel>
          $<TARGET_FILE_DIR:delivery-kernel>/kernel
  COMMENT "Creating build/kernel compatibility symlink")
