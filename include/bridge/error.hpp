#pragma once

#include <stdexcept>
#include <string>

namespace bridge {

enum class ErrorCode {
  Ok = 0,
  Usage = 2,
  Io = 3,
  Parse = 4,
  Grid = 5,
  Reference = 6,
  Accuracy = 7,
  Scope = 8,
  Internal = 9,
};

inline const char* error_name(ErrorCode code) noexcept {
  switch (code) {
    case ErrorCode::Ok:
      return "OK";
    case ErrorCode::Usage:
      return "E_USAGE";
    case ErrorCode::Io:
      return "E_IO";
    case ErrorCode::Parse:
      return "E_PARSE";
    case ErrorCode::Grid:
      return "E_GRID";
    case ErrorCode::Reference:
      return "E_REFERENCE";
    case ErrorCode::Accuracy:
      return "E_ACCURACY";
    case ErrorCode::Scope:
      return "E_SCOPE";
    case ErrorCode::Internal:
      return "E_INTERNAL";
  }
  return "E_INTERNAL";
}

class AppError final : public std::runtime_error {
 public:
  AppError(ErrorCode code, std::string message)
      : std::runtime_error(std::move(message)), code_(code) {}

  ErrorCode code() const noexcept { return code_; }

 private:
  ErrorCode code_;
};

}  // namespace bridge
