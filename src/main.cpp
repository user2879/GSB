#include <exception>
#include <iostream>
#include <string>

#include "rainfall/io.hpp"

int main(int argc, char** argv) {
  rainfall::RunConfig config;
  for (int index = 1; index < argc; ++index) {
    const std::string argument = argv[index];
    if ((argument == "--output" || argument == "-o") && index + 1 < argc) {
      config.output_path = argv[++index];
    } else if ((argument == "--summary" || argument == "-s") &&
               index + 1 < argc) {
      config.summary_path = argv[++index];
    } else if (argument.rfind("--", 0) == 0) {
      std::cerr << "unknown option: " << argument << '\n';
      return 2;
    } else if (config.input_path.empty()) {
      config.input_path = argument;
    } else {
      std::cerr << "unexpected positional argument: " << argument << '\n';
      return 2;
    }
  }

  if (config.input_path.empty()) {
    std::cerr << "usage: rainfall_cli <input.txt> [--output out.csv] "
                 "[--summary summary.txt]\n";
    return 2;
  }

  try {
    rainfall::run_stream(config);
  } catch (const std::exception& error) {
    std::cerr << "error: " << error.what() << '\n';
    return 1;
  }
  return 0;
}
