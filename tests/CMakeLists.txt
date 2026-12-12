add_executable(unit_tests unit_tests.cpp ../src/engine.cpp ../src/io.cpp)
target_include_directories(unit_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME unit_tests COMMAND unit_tests
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

add_executable(edge_tests edge_tests.cpp ../src/engine.cpp ../src/io.cpp)
target_include_directories(edge_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME edge_tests COMMAND edge_tests
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
