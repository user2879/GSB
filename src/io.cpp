#include "rainfall/io.hpp"

#include <cctype>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace rainfall {
namespace {

std::string lower(std::string value) {
  for (char& character : value) {
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  }
  return value;
}

std::vector<std::string> tokenize(const std::string& line) {
  std::istringstream stream(line);
  std::vector<std::string> tokens;
  std::string token;
  while (stream >> token) tokens.push_back(token);
  return tokens;
}

double parse_double(const std::string& token, std::size_t line_number) {
  try {
    std::size_t consumed = 0;
    const double value = std::stod(token, &consumed);
    if (consumed != token.size()) throw std::runtime_error("bad number");
    return value;
  } catch (const std::exception&) {
    if (lower(token) == "na" || lower(token) == "nan" || token == "-") {
      return std::numeric_limits<double>::quiet_NaN();
    }
    throw std::runtime_error("malformed numeric field on line " +
                             std::to_string(line_number));
  }
}

bool parse_missing_flag(const std::string& token) {
  const std::string normalized = lower(token);
  return normalized == "1" || normalized == "true" || normalized == "m" ||
         normalized == "missing";
}

void write_row(std::ostream& out, const Estimate& estimate,
               const Record& record) {
  out << estimate.index << ',' << record.station_id << ','
      << (estimate.valid_record ? "OK" : "MISS") << ',' << std::fixed
      << std::setprecision(6) << estimate.estimate << ',' << estimate.lower
      << ',' << estimate.upper << ',' << estimate.width << ','
      << estimate.valid_count << '\n';
}

}  // namespace

Summary run_stream(const RunConfig& config) {
  std::ifstream input(config.input_path);
  if (!input) {
    throw std::runtime_error("cannot open input file: " + config.input_path);
  }

  std::ofstream output_file;
  std::ofstream summary_file;
  std::ostream* output = &std::cout;
  if (!config.output_path.empty()) {
    output_file.open(config.output_path);
    if (!output_file) {
      throw std::runtime_error("cannot open output file: " +
                               config.output_path);
    }
    output = &output_file;
  }
  if (!config.summary_path.empty()) {
    summary_file.open(config.summary_path);
    if (!summary_file) {
      throw std::runtime_error("cannot open summary file: " +
                               config.summary_path);
    }
  }

  OnlineEstimator estimator;
  *output << "index,station,status,estimate,lower,upper,width,valid_count\n";

  std::string line;
  std::size_t line_number = 0;
  while (std::getline(input, line)) {
    ++line_number;
    const std::vector<std::string> tokens = tokenize(line);
    if (tokens.empty() || tokens.front().rfind('#', 0) == 0) continue;

    if (tokens.front().rfind('@', 0) == 0) {
      if (tokens.front() == "@standard_period") {
        if (tokens.size() != 2) {
          throw std::runtime_error(
              "@standard_period expects one value, line " +
              std::to_string(line_number));
        }
        const double period = parse_double(tokens[1], line_number);
        if (!(period > 0.0)) {
          throw std::runtime_error(
              "@standard_period must be positive, line " +
              std::to_string(line_number));
        }
        estimator = OnlineEstimator(period);
      } else if (tokens.front() == "@weight") {
        if (tokens.size() != 3) {
          throw std::runtime_error(
              "@weight expects <station_id> <weight>, line " +
              std::to_string(line_number));
        }
        estimator.set_station_weight(tokens[1],
                                     parse_double(tokens[2], line_number));
      } else {
        throw std::runtime_error("unknown directive " + tokens.front() +
                                 " on line " + std::to_string(line_number));
      }
      continue;
    }

    if (tokens.size() != 4) {
      throw std::runtime_error(
          "record must have 4 fields: station duration reading missing, line " +
          std::to_string(line_number));
    }

    Record record;
    record.station_id = tokens[0];
    record.duration = parse_double(tokens[1], line_number);
    record.reading = parse_double(tokens[2], line_number);
    record.missing = parse_missing_flag(tokens[3]);

    const Estimate estimate = estimator.process(record);
    write_row(*output, estimate, record);
  }

  const Summary summary = estimator.summary();
  if (summary_file.is_open()) {
    write_summary(summary_file, summary);
  } else {
    write_summary(std::cerr, summary);
  }
  return summary;
}

void write_summary(std::ostream& out, const Summary& summary) {
  out << "total_records=" << summary.total_records << '\n'
      << "valid_records=" << summary.valid_records << '\n'
      << "missing_records=" << summary.missing_records << '\n'
      << "capped_records=" << summary.capped_records << '\n'
      << "discarded_records=" << summary.discarded_records << '\n'
      << "station_count=" << summary.station_count << '\n'
      << std::fixed << std::setprecision(6)
      << "stable_estimate=" << summary.stable_estimate << '\n'
      << "late_interval_width=" << summary.late_interval_width << '\n'
      << "late_half_width=" << summary.late_half_width << '\n'
      << "resident_bytes=" << summary.resident_bytes << '\n';
}

}  // namespace rainfall
