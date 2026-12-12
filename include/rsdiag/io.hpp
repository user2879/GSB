#pragma once

#include "rsdiag/diagnostic.hpp"

#include <functional>
#include <string>
#include <vector>

namespace rsdiag {

using BatchCallback = std::function<void(BatchRecord&&)>;

Policy load_policy_file(const std::string& path);
void stream_batches_file(const std::string& path, const BatchCallback& callback);
std::vector<BatchRecord> load_batches_file(const std::string& path);
std::vector<LedgerEntry> load_ledger_file(const std::string& path);

void write_text_file(const std::string& path, const std::string& contents);
std::string read_text_file(const std::string& path);

}  // namespace rsdiag

