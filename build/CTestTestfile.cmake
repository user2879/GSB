# CMake generated Testfile for 
# Source directory: /home/zsl/feedback/uidfc5909d3-default-5
# Build directory: /home/zsl/feedback/uidfc5909d3-default-5/build
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test(unit_tests "/home/zsl/feedback/uidfc5909d3-default-5/build/test_unit")
set_tests_properties(unit_tests PROPERTIES  _BACKTRACE_TRIPLES "/home/zsl/feedback/uidfc5909d3-default-5/CMakeLists.txt;27;add_test;/home/zsl/feedback/uidfc5909d3-default-5/CMakeLists.txt;0;")
add_test(scenario_tests "/home/zsl/feedback/uidfc5909d3-default-5/build/test_scenarios")
set_tests_properties(scenario_tests PROPERTIES  _BACKTRACE_TRIPLES "/home/zsl/feedback/uidfc5909d3-default-5/CMakeLists.txt;31;add_test;/home/zsl/feedback/uidfc5909d3-default-5/CMakeLists.txt;0;")
add_test(cli_smoke "/home/zsl/feedback/uidfc5909d3-default-5/build/rainfall_cli" "/home/zsl/feedback/uidfc5909d3-default-5/examples/sample_input.txt" "--output" "/home/zsl/feedback/uidfc5909d3-default-5/build/cli_out.csv" "--summary" "/home/zsl/feedback/uidfc5909d3-default-5/build/cli_summary.txt")
set_tests_properties(cli_smoke PROPERTIES  _BACKTRACE_TRIPLES "/home/zsl/feedback/uidfc5909d3-default-5/CMakeLists.txt;33;add_test;/home/zsl/feedback/uidfc5909d3-default-5/CMakeLists.txt;0;")
