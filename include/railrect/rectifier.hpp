#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "railrect/types.hpp"

namespace railrect {

class Rectifier {
 public:
  explicit Rectifier(std::vector<LatencySample>* latency_sink = nullptr);

  void submit(CommandRecord command);

  const std::vector<CommandRecord>& commands() const { return ledger_; }
  std::vector<const CommandRecord*> dispatch_entries() const;

 private:
  void apply_event(CommandRecord& wrapper, Event& event);
  bool apply_correction(CommandRecord& target, Event& event);

  std::vector<CommandRecord> ledger_;
  std::unordered_map<std::string, std::size_t> latest_reveal_;
  std::vector<LatencySample>* latency_sink_;
};

}  // namespace railrect
