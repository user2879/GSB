#include "gsb/generator.hpp"

#include "gsb/json.hpp"
#include "gsb/path.hpp"
#include "gsb/wire.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <numeric>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace gsb {
namespace {

struct RecordPlan {
  uint64_t record_id = 0;
  std::vector<uint8_t> path;
  uint32_t declared_points = 0;
  bool include_metadata = true;
  bool complete_chunks = true;
  bool truncated = false;
  bool conflict = false;
  RecordState expected_state = RecordState::Complete;
  MaskSummary expected_mask;
  std::vector<std::string> flags;
  bool allowlisted = false;
  bool force_needs_review = false;
};

struct EncodedPacket {
  uint64_t record_id = 0;
  bool metadata = false;
  uint32_t sequence = 0;
  std::vector<uint8_t> bytes;
};

std::string bboxJson(const BBox& bbox) {
  if (!bbox.valid) {
    return "null";
  }
  return "[" + std::to_string(bbox.min_x) + "," + std::to_string(bbox.min_y) +
         "," + std::to_string(bbox.max_x) + "," + std::to_string(bbox.max_y) +
         "]";
}

std::string flagsJson(const std::vector<std::string>& flags) {
  std::string out = "[";
  for (size_t i = 0; i < flags.size(); ++i) {
    if (i != 0) {
      out.push_back(',');
    }
    out += '"';
    out += jsonEscape(flags[i]);
    out += '"';
  }
  out.push_back(']');
  return out;
}

void appendUnsigned(std::vector<uint8_t>& bytes, uint64_t value) {
  const std::vector<uint8_t> encoded = encodeUnsignedVarint(value);
  bytes.insert(bytes.end(), encoded.begin(), encoded.end());
}

void appendSigned(std::vector<uint8_t>& bytes, int64_t value) {
  const std::vector<uint8_t> encoded = encodeSignedVarint(value);
  bytes.insert(bytes.end(), encoded.begin(), encoded.end());
}

void appendOperation(std::vector<uint8_t>& path, PathOpcode opcode,
                     uint64_t count) {
  path.push_back(static_cast<uint8_t>(opcode));
  appendUnsigned(path, count);
}

void appendAbsolutePoint(std::vector<uint8_t>& path, int64_t x, int64_t y) {
  appendSigned(path, x);
  appendSigned(path, y);
}

void appendRelativePoint(std::vector<uint8_t>& path, int64_t dx, int64_t dy) {
  appendSigned(path, dx);
  appendSigned(path, dy);
}

std::vector<uint8_t> metadataFrame(uint64_t id, uint32_t path_bytes,
                                   uint32_t declared_points) {
  const auto header = encodeFrameHeader(FrameType::Metadata, 0, id, 0,
                                        path_bytes, declared_points, crc32(nullptr, 0));
  return std::vector<uint8_t>(header.begin(), header.end());
}

std::vector<uint8_t> chunkFrame(uint64_t id, uint32_t offset,
                                const uint8_t* data, uint32_t size) {
  const uint32_t payload_crc = crc32(data, size);
  const auto header = encodeFrameHeader(FrameType::PathChunk, 0, id, size,
                                        offset, 0, payload_crc);
  std::vector<uint8_t> frame(header.begin(), header.end());
  frame.insert(frame.end(), data, data + size);
  return frame;
}

std::map<std::string, std::pair<uint64_t, uint64_t>> profileDefaults() {
  return {
      {"smoke", {12, 96u * 1024u}},
      {"tiny", {48, 512u * 1024u}},
      {"small", {400, 25ull * 1024ull * 1024ull / 4ull}},
      {"mid", {1200, 22ull * 1024ull * 1024ull}},
      {"max", {2400, 40ull * 1024ull * 1024ull}},
      {"mixed", {1000, 9ull * 1024ull * 1024ull}},
  };
}

RecordPlan makeNormalRecord(uint64_t id, uint32_t width, uint32_t height,
                            uint32_t points, uint64_t seed) {
  std::mt19937_64 random(seed ^ (id * 0x9E3779B97F4A7C15ull));
  RecordPlan plan;
  plan.record_id = id;

  const bool out_of_bounds = id % 127u == 0;
  const bool implicit = id % 977u == 0;
  const bool closed = id % 971u == 0;
  const bool mismatch = id % 997u == 0;
  const bool empty = id % 991u == 0;
  const bool single = id % 983u == 0;
  const bool invalid = id % 953u == 0;
  const bool needs_review = id % 1009u == 0;

  int64_t x = static_cast<int64_t>(random() % width);
  int64_t y = static_cast<int64_t>(random() % height);
  appendOperation(plan.path, PathOpcode::MoveAbsolute, 1);
  appendAbsolutePoint(plan.path, x, y);
  uint64_t actual_points = 1;

  if (implicit && points >= 8) {
    plan.path.clear();
    appendOperation(plan.path, PathOpcode::MoveAbsolute, 4);
    for (unsigned i = 0; i < 4; ++i) {
      x = std::clamp<int64_t>(x + static_cast<int64_t>(random() % 9) - 4, 0,
                              width - 1);
      y = std::clamp<int64_t>(y + static_cast<int64_t>(random() % 9) - 4, 0,
                              height - 1);
      appendAbsolutePoint(plan.path, x, y);
    }
    actual_points = 4;
  }

  uint32_t remaining = points > actual_points ? points - static_cast<uint32_t>(actual_points) : 0;
  const uint32_t batch = 64;
  while (remaining > 0) {
    const uint32_t count = std::min(batch, remaining);
    appendOperation(plan.path, PathOpcode::LineRelative, count);
    for (uint32_t i = 0; i < count; ++i) {
      int64_t dx = 0;
      int64_t dy = 0;
      if (out_of_bounds && (i % 17u) == 0) {
        dx = (i & 1u) ? 8000 : -8000;
        dy = (i & 2u) ? 6000 : -6000;
      } else {
        dx = static_cast<int64_t>(random() % 11) - 5;
        dy = static_cast<int64_t>(random() % 11) - 5;
      }
      if (!out_of_bounds) {
        const int64_t old_x = x;
        const int64_t old_y = y;
        x = std::clamp<int64_t>(x + dx, 0, static_cast<int64_t>(width) - 1);
        y = std::clamp<int64_t>(y + dy, 0, static_cast<int64_t>(height) - 1);
        dx = x - old_x;
        dy = y - old_y;
      } else {
        x += dx;
        y += dy;
      }
      appendRelativePoint(plan.path, dx, dy);
      ++actual_points;
    }
    remaining -= count;
  }

  if (implicit && points >= actual_points + 4) {
    appendOperation(plan.path, PathOpcode::RepeatPrevious, 4);
    for (unsigned i = 0; i < 4; ++i) {
      int64_t dx = static_cast<int64_t>(random() % 7) - 3;
      int64_t dy = static_cast<int64_t>(random() % 7) - 3;
      appendRelativePoint(plan.path, dx, dy);
      ++actual_points;
    }
  }
  if (closed) {
    plan.path.push_back(static_cast<uint8_t>(PathOpcode::Close));
  }
  if (empty) {
    plan.path.push_back(static_cast<uint8_t>(PathOpcode::Empty));
  }
  if (single) {
    appendOperation(plan.path, PathOpcode::MoveAbsolute, 1);
    appendAbsolutePoint(plan.path,
                        static_cast<int64_t>(random() % width),
                        static_cast<int64_t>(random() % height));
    ++actual_points;
  }
  if (invalid) {
    plan.path.push_back(0x7Fu);
  }

  plan.declared_points =
      static_cast<uint32_t>(actual_points + (mismatch ? 1u : 0u));
  plan.force_needs_review = needs_review && !(empty || single || invalid || mismatch);

  PathDecodeResult decoded = decodeAndRasterize(plan.path, plan.declared_points,
                                                width, height);
  plan.expected_state = decoded.state;
  plan.expected_mask = decoded.mask;
  plan.flags = decoded.flags;
  plan.allowlisted = decoded.state == RecordState::Complete &&
                     decoded.geometry_reliable && !plan.force_needs_review;
  return plan;
}

RecordPlan makeSmokeRecord(uint64_t id, uint32_t width, uint32_t height) {
  RecordPlan plan;
  plan.record_id = id;
  switch (id % 12u) {
    case 0: {
      appendOperation(plan.path, PathOpcode::MoveAbsolute, 1);
      appendAbsolutePoint(plan.path, 10, 10);
      appendOperation(plan.path, PathOpcode::LineRelative, 3);
      appendRelativePoint(plan.path, 10, 0);
      appendRelativePoint(plan.path, 0, 10);
      appendRelativePoint(plan.path, -10, 0);
      plan.path.push_back(static_cast<uint8_t>(PathOpcode::Close));
      plan.declared_points = 4;
      break;
    }
    case 1:
      plan.path.push_back(static_cast<uint8_t>(PathOpcode::Empty));
      plan.declared_points = 0;
      break;
    case 2:
      appendOperation(plan.path, PathOpcode::MoveAbsolute, 1);
      appendAbsolutePoint(plan.path, 100, 100);
      plan.declared_points = 1;
      break;
    case 3:
      appendOperation(plan.path, PathOpcode::MoveAbsolute, 1);
      appendAbsolutePoint(plan.path, 20, 30);
      appendOperation(plan.path, PathOpcode::LineAbsolute, 2);
      appendAbsolutePoint(plan.path, 30, 30);
      appendAbsolutePoint(plan.path, 40, 40);
      plan.declared_points = 4;
      break;
    case 4:
      appendOperation(plan.path, PathOpcode::MoveAbsolute, 3);
      appendAbsolutePoint(plan.path, 50, 50);
      appendAbsolutePoint(plan.path, 60, 55);
      appendAbsolutePoint(plan.path, 70, 60);
      plan.declared_points = 3;
      break;
    case 5:
      appendOperation(plan.path, PathOpcode::MoveAbsolute, 1);
      appendAbsolutePoint(plan.path, 200, 200);
      appendOperation(plan.path, PathOpcode::LineRelative, 3);
      appendRelativePoint(plan.path, 30000, 0);
      appendRelativePoint(plan.path, -60000, 30000);
      appendRelativePoint(plan.path, 30000, -30000);
      plan.declared_points = 4;
      break;
    default: {
      appendOperation(plan.path, PathOpcode::MoveAbsolute, 1);
      appendAbsolutePoint(plan.path, 40 + static_cast<int64_t>(id), 80);
      appendOperation(plan.path, PathOpcode::LineRelative, 8);
      for (int i = 0; i < 8; ++i) {
        appendRelativePoint(plan.path, 6, (i % 2 == 0) ? 4 : -4);
      }
      plan.declared_points = 9;
      break;
    }
  }
  PathDecodeResult decoded = decodeAndRasterize(plan.path, plan.declared_points,
                                                width, height);
  plan.expected_state = decoded.state;
  plan.expected_mask = decoded.mask;
  plan.flags = decoded.flags;
  plan.allowlisted = decoded.state == RecordState::Complete &&
                     decoded.geometry_reliable;
  return plan;
}

std::vector<RecordPlan> buildSmokePlans(uint32_t width, uint32_t height) {
  std::vector<RecordPlan> plans;
  for (uint64_t id = 1; id <= 9; ++id) {
    plans.push_back(makeSmokeRecord(id, width, height));
  }

  RecordPlan incomplete;
  incomplete.record_id = 10;
  incomplete.path = {static_cast<uint8_t>(PathOpcode::MoveAbsolute)};
  appendUnsigned(incomplete.path, 1);
  appendAbsolutePoint(incomplete.path, 20, 20);
  incomplete.declared_points = 1;
  incomplete.complete_chunks = false;
  incomplete.expected_state = RecordState::Incomplete;
  plans.push_back(std::move(incomplete));

  RecordPlan missing_metadata;
  missing_metadata.record_id = 11;
  missing_metadata.include_metadata = false;
  appendOperation(missing_metadata.path, PathOpcode::MoveAbsolute, 1);
  appendAbsolutePoint(missing_metadata.path, 30, 30);
  missing_metadata.declared_points = 1;
  missing_metadata.expected_state = RecordState::MissingMetadata;
  plans.push_back(std::move(missing_metadata));

  RecordPlan truncated;
  truncated.record_id = 12;
  appendOperation(truncated.path, PathOpcode::MoveAbsolute, 1);
  appendAbsolutePoint(truncated.path, 70, 70);
  appendOperation(truncated.path, PathOpcode::LineRelative, 4);
  for (int i = 0; i < 4; ++i) {
    appendRelativePoint(truncated.path, 8, 2);
  }
  truncated.declared_points = 5;
  truncated.complete_chunks = false;
  truncated.truncated = true;
  truncated.expected_state = RecordState::Incomplete;
  plans.push_back(std::move(truncated));
  return plans;
}

bool makeDirectories(const std::string& path, std::string& error) {
  std::error_code ec;
  std::filesystem::create_directories(path, ec);
  if (ec) {
    error = "cannot create directory " + path + ": " + ec.message();
    return false;
  }
  return true;
}

bool writeBinary(const std::string& path, const std::vector<uint8_t>& bytes,
                 std::string& error) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    error = "cannot create " + path;
    return false;
  }
  output.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  if (!output) {
    error = "failed while writing " + path;
    return false;
  }
  return true;
}

bool writeText(const std::string& path, const std::string& text,
               std::string& error) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) {
    error = "cannot create " + path;
    return false;
  }
  output.write(text.data(), static_cast<std::streamsize>(text.size()));
  if (!output) {
    error = "failed while writing " + path;
    return false;
  }
  return true;
}

}

bool generateCorpus(const GenerateOptions& options, GenerateReport& report,
                    std::string& error) {
  report = GenerateReport{};
  if (options.out_dir.empty()) {
    error = "generate requires --out-dir";
    return false;
  }
  if (options.width == 0 || options.height == 0) {
    error = "canvas dimensions must be positive";
    return false;
  }
  if (!makeDirectories(options.out_dir, error)) {
    return false;
  }

  const auto defaults = profileDefaults();
  if (defaults.find(options.profile) == defaults.end()) {
    error = "unknown profile " + options.profile;
    return false;
  }

  uint32_t record_count = options.records;
  uint64_t target_bytes = options.target_bytes;
  if (record_count == 0 || target_bytes == 0) {
    const auto it = defaults.find(options.profile);
    if (record_count == 0) {
      record_count = static_cast<uint32_t>(it->second.first);
    }
    if (target_bytes == 0) {
      target_bytes = it->second.second;
    }
  }
  if (record_count > 100000u) {
    error = "record count exceeds generator limit";
    return false;
  }

  std::vector<RecordPlan> plans;
  if (options.profile == "smoke" && options.records == 0 &&
      options.target_bytes == 0) {
    plans = buildSmokePlans(options.width, options.height);
  } else {
    const uint64_t budget = (target_bytes * 97ull) / 100ull;
    const uint64_t usable = budget > (record_count * 48ull)
                                ? budget - record_count * 48ull
                                : budget / 2ull;
    const uint32_t default_points = static_cast<uint32_t>(
        std::clamp<uint64_t>(usable / (record_count * 2ull), 32ull, 250000ull));
    plans.reserve(record_count);
    for (uint32_t i = 0; i < record_count; ++i) {
      const uint64_t id = static_cast<uint64_t>(i + 1);
      RecordPlan plan = makeNormalRecord(
          id, options.width, options.height, default_points,
          options.seed + static_cast<uint64_t>(i) * 17ull);
      if (options.profile == "mixed" && id % 211u == 0) {
        plan.force_needs_review = true;
        plan.allowlisted = false;
      }
      plans.push_back(std::move(plan));
    }
  }

  std::vector<EncodedPacket> packets;
  packets.reserve(plans.size() * 4u);
  const uint32_t chunk_bytes = std::max<uint32_t>(1u, options.chunk_bytes);
  for (const RecordPlan& plan : plans) {
    if (plan.include_metadata) {
      EncodedPacket metadata;
      metadata.record_id = plan.record_id;
      metadata.metadata = true;
      metadata.bytes = metadataFrame(
          plan.record_id, static_cast<uint32_t>(plan.path.size()),
          plan.declared_points);
      packets.push_back(std::move(metadata));
    }
    uint32_t chunk_count = static_cast<uint32_t>(
        (plan.path.size() + chunk_bytes - 1u) / chunk_bytes);
    if (plan.path.empty()) {
      chunk_count = 0;
    }
    uint32_t emitted = 0;
    for (uint32_t offset = 0; offset < plan.path.size(); offset += chunk_bytes) {
      EncodedPacket chunk;
      chunk.record_id = plan.record_id;
      chunk.sequence = emitted++;
      const uint32_t count =
          std::min<uint32_t>(chunk_bytes,
                             static_cast<uint32_t>(plan.path.size()) - offset);
      if (!plan.complete_chunks && emitted == chunk_count) {
        break;
      }
      chunk.bytes = chunkFrame(plan.record_id, offset, plan.path.data() + offset,
                               count);
      packets.push_back(std::move(chunk));
    }
  }

  std::mt19937_64 schedule_random(options.seed ^ 0xD1B54A32D192ED03ull);
  std::shuffle(packets.begin(), packets.end(), schedule_random);
  if (options.profile == "smoke") {
    std::stable_sort(packets.begin(), packets.end(),
                     [](const EncodedPacket& left, const EncodedPacket& right) {
                       return left.record_id < right.record_id;
                     });
  }

  std::vector<uint8_t> stream;
  stream.reserve(static_cast<size_t>(target_bytes));
  for (const EncodedPacket& packet : packets) {
    stream.insert(stream.end(), packet.bytes.begin(), packet.bytes.end());
  }

  uint64_t truncated_frames = 0;
  if (options.tail_truncate) {
    std::vector<uint8_t> partial =
        metadataFrame(999999, 1024, 64);
    partial.resize(std::max<size_t>(16, partial.size() * 2u / 3u));
    stream.insert(stream.end(), partial.begin(), partial.end());
    ++truncated_frames;
  }
  if (options.profile == "smoke") {
    const auto truncated_plan = std::find_if(
        plans.begin(), plans.end(),
        [](const RecordPlan& plan) { return plan.truncated; });
    if (truncated_plan != plans.end()) {
      std::vector<uint8_t> partial = chunkFrame(
          truncated_plan->record_id,
          static_cast<uint32_t>(truncated_plan->path.size() / 2u),
          truncated_plan->path.data() + truncated_plan->path.size() / 2u,
          static_cast<uint32_t>(truncated_plan->path.size() -
                                truncated_plan->path.size() / 2u));
      partial.resize(partial.size() * 2u / 3u);
      stream.insert(stream.end(), partial.begin(), partial.end());
      ++truncated_frames;
    }
  }

  const std::string stream_path = options.out_dir + "/stream.gsbv";
  const std::string reference_path = options.out_dir + "/reference.jsonl";
  const std::string allowlist_path = options.out_dir + "/allowlist.jsonl";
  const std::string manifest_path = options.out_dir + "/manifest.json";
  if (!writeBinary(stream_path, stream, error)) {
    return false;
  }

  std::string reference_text;
  std::string allowlist_text;
  uint64_t presentable = 0;
  uint64_t needs_review = 0;
  uint64_t returned = 0;
  for (const RecordPlan& plan : plans) {
    uint64_t pixels = plan.expected_mask.valid_pixels;
    BBox bbox = plan.expected_mask.bbox;
    RecordState declared_state = plan.expected_state;
    if (plan.force_needs_review && plan.expected_state == RecordState::Complete) {
      pixels += 5;
      if (bbox.valid) {
        bbox.min_x += 2;
        bbox.max_x += 2;
      }
      ++needs_review;
    } else if (plan.expected_state == RecordState::Complete) {
      ++presentable;
    } else {
      ++returned;
    }
    reference_text += "{\"record_id\":" + std::to_string(plan.record_id) +
                      ",\"width\":" + std::to_string(options.width) +
                      ",\"height\":" + std::to_string(options.height) +
                      ",\"valid_pixels\":" + std::to_string(pixels) +
                      ",\"bbox\":" + bboxJson(bbox) +
                      ",\"mask_digest\":\"" + std::to_string(plan.expected_mask.digest) +
                      "\",\"status\":\"" + recordStateName(declared_state) +
                      "\",\"flags\":" + flagsJson(plan.flags) + "}\n";
    if (plan.allowlisted) {
      allowlist_text += "{\"record_id\":" + std::to_string(plan.record_id) +
                        ",\"presentable\":true}\n";
    }
  }
  if (!writeText(reference_path, reference_text, error) ||
      !writeText(allowlist_path, allowlist_text, error)) {
    return false;
  }

  std::ostringstream manifest;
  manifest << "{\n";
  manifest << "  \"profile\": \"" << jsonEscape(options.profile) << "\",\n";
  manifest << "  \"seed\": " << options.seed << ",\n";
  manifest << "  \"canvas\": {\"width\": " << options.width
           << ", \"height\": " << options.height << "},\n";
  manifest << "  \"record_count\": " << plans.size() << ",\n";
  manifest << "  \"frame_count\": " << packets.size() << ",\n";
  manifest << "  \"stream_bytes\": " << stream.size() << ",\n";
  manifest << "  \"truncated_frames\": " << truncated_frames << ",\n";
  manifest << "  \"expected_presentable\": " << presentable << ",\n";
  manifest << "  \"expected_needs_review\": " << needs_review << ",\n";
  manifest << "  \"expected_return\": " << returned << "\n";
  manifest << "}\n";
  if (!writeText(manifest_path, manifest.str(), error)) {
    return false;
  }

  report.stream_path = stream_path;
  report.reference_path = reference_path;
  report.allowlist_path = allowlist_path;
  report.manifest_path = manifest_path;
  report.stream_bytes = stream.size();
  report.frame_count = packets.size();
  report.record_count = plans.size();
  report.presentable_count = presentable;
  report.needs_review_count = needs_review;
  report.return_count = returned;
  report.truncated_frames = truncated_frames;
  return true;
}

}
