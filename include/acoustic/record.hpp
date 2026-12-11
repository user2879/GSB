#pragma once

#include <cstdint>
#include <string>

namespace acoustic {

struct Record {
  uint64_t line = 0;
  std::string id;
  std::string device;
  std::string state;
  double duration = 0.0;
  double time = 0.0;
  std::string durationText;
  std::string timeText;
  int stateId = -1;
  int bin = -1;
  int durationClass = -1;
  bool missingDuration = false;
  bool zeroDuration = false;
  bool outOfOrder = false;
};

struct QuerySpec {
  std::string device;
  double start = 0.0;
  double end = 0.0;
  bool valid = false;
  std::string startText;
  std::string endText;
};

}  // namespace acoustic
