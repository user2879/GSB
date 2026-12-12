#include "railrect/rectifier.hpp"

#include "railrect/codec.hpp"

#include <chrono>
#include <algorithm>
#include <cctype>

namespace railrect {

namespace {

std::string lowerAscii(std::string value) {
  for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}

}  // namespace

Rectifier::Rectifier(std::vector<LatencySample>* latency_sink)
    : latency_sink_(latency_sink) {}

void Rectifier::submit(CommandRecord command) {
  const auto started = std::chrono::steady_clock::now();
  const std::uint64_t end_offset = command.end_offset;
  const std::uint64_t seq = command.seq;
  const std::string command_id = command.command_id;
  const std::string kind = command.kind;
  const bool structurally_valid = command.status == kStatusOk;

  ledger_.push_back(std::move(command));
  CommandRecord& row = ledger_.back();

  if (!structurally_valid) {
    row.disposition = "MANUAL_REVIEW_" + row.status;
    row.needs_manual_review = true;
    return;
  }

  if (row.kind == "REVEAL") {
    auto existing = latest_reveal_.find(row.command_id);
    if (existing != latest_reveal_.end()) {
      CommandRecord& previous = ledger_[existing->second];
      previous.effective = false;
      previous.disposition = (previous.disposition == "REVOKED")
                                 ? "SUPERSEDED_AFTER_REVOCATION"
                                 : "SUPERSEDED_BY_DUPLICATE";
    }

    row.effective = true;
    row.disposition = (row.sections.empty() && row.blocks.empty())
                          ? "HEADER_ONLY_EFFECTIVE"
                          : "EFFECTIVE";
    latest_reveal_[row.command_id] = ledger_.size() - 1;
  }

  for (Event& event : row.events) {
    apply_event(row, event);
  }

  if (row.kind == "CORRECTION") {
    bool all_applied = true;
    for (const Event& event : row.events) {
      if (!event.applied) all_applied = false;
    }
    row.disposition = all_applied ? "CORRECTION_APPLIED" : "CORRECTION_TARGET_MISSING";
    row.needs_manual_review = !all_applied;
  } else if (row.kind == "CANCELLATION") {
    bool all_applied = true;
    for (const Event& event : row.events) {
      if (!event.applied) all_applied = false;
    }
    row.disposition = all_applied ? "REVOCATION_APPLIED" : "REVOCATION_TARGET_MISSING";
    row.needs_manual_review = !all_applied;
  }

  if (latency_sink_ != nullptr) {
    const auto finished = std::chrono::steady_clock::now();
    const std::int64_t latency_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(finished - started).count();
    latency_sink_->push_back({seq, command_id, kind, end_offset, latency_ns});
  }
}

std::vector<const CommandRecord*> Rectifier::dispatch_entries() const {
  std::vector<const CommandRecord*> result;
  for (const CommandRecord& row : ledger_) {
    if (row.kind == "REVEAL" && row.status == kStatusOk && row.effective) {
      result.push_back(&row);
    }
  }
  return result;
}

void Rectifier::apply_event(CommandRecord& wrapper, Event& event) {
  std::string target_id = event.target;
  if (target_id.empty()) target_id = wrapper.command_id;

  auto target_it = latest_reveal_.find(target_id);
  if (target_it == latest_reveal_.end()) {
    event.applied = false;
    event.message = "target command not found: " + target_id;
    wrapper.needs_manual_review = true;
    return;
  }

  CommandRecord& target = ledger_[target_it->second];
  const std::string op = lowerAscii(event.op);

  if (op == "revoke") {
    event.applied = true;
    event.message = "command revoked";
    target.effective = false;
    target.disposition = "REVOKED";
    target.revision += 1;
    target.final_source_seq = wrapper.seq;
    return;
  }

  if (op == "correct") {
    if (apply_correction(target, event)) {
      event.applied = true;
      event.message = "field corrected";
      target.revision += 1;
      target.final_source_seq = wrapper.seq;
    } else {
      event.applied = false;
      event.message = "correction value or target element is invalid";
      wrapper.needs_manual_review = true;
    }
    return;
  }

  event.applied = false;
  event.message = "unknown event operation: " + event.op;
  wrapper.needs_manual_review = true;
}

bool Rectifier::apply_correction(CommandRecord& target, Event& event) {
  const std::string field = lowerAscii(event.field);

  if (field == "speed_kmh" || field == "speed") {
    long long speed = -1;
    if (!parseLeadingInteger(event.value, speed) || speed < 0 || speed > 1000) return false;
    target.speed_kmh = static_cast<int>(speed);
    for (Section& section : target.sections) section.speed_kmh = target.speed_kmh;
    return true;
  }

  if (field == "category") {
    target.category = event.value;
    return true;
  }

  if (field == "note" || field == "remark") {
    target.note = event.value;
    return true;
  }

  const bool is_mileage = field == "start_m" || field == "start" ||
                          field == "end_m" || field == "end";
  const bool is_station = field == "from_station" || field == "from" ||
                          field == "to_station" || field == "to" || field == "line";
  if (!is_mileage && !is_station) return false;

  std::vector<Section*> selected_sections;
  std::vector<BlockInterval*> selected_blocks;

  if (!event.section_id.empty()) {
    for (Section& section : target.sections) {
      if (section.section_id == event.section_id) selected_sections.push_back(&section);
    }
    for (BlockInterval& block : target.blocks) {
      if (block.block_id == event.section_id) selected_blocks.push_back(&block);
    }
    if (selected_sections.empty() && selected_blocks.empty()) return false;
  } else {
    selected_sections.reserve(target.sections.size());
    for (Section& section : target.sections) selected_sections.push_back(&section);
    selected_blocks.reserve(target.blocks.size());
    for (BlockInterval& block : target.blocks) selected_blocks.push_back(&block);
  }

  if (is_mileage) {
    std::int64_t meters = 0;
    if (!parseMileageMeters(event.value, meters)) return false;
    const bool is_start = field == "start_m" || field == "start";
    for (Section* section : selected_sections) {
      if (is_start) section->start_m = meters;
      else section->end_m = meters;
    }
    for (BlockInterval* block : selected_blocks) {
      if (is_start) block->start_m = meters;
      else block->end_m = meters;
    }
  } else if (field == "line") {
    for (Section* section : selected_sections) section->line = event.value;
    for (BlockInterval* block : selected_blocks) block->line = event.value;
  } else if (field == "from_station" || field == "from") {
    for (Section* section : selected_sections) section->from_station = event.value;
    for (BlockInterval* block : selected_blocks) block->from_station = event.value;
  } else {
    for (Section* section : selected_sections) section->to_station = event.value;
    for (BlockInterval* block : selected_blocks) block->to_station = event.value;
  }
  return true;
}

}  // namespace railrect
