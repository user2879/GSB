#include "gsb/kernel.hpp"

#include "gsb/json.hpp"
#include "gsb/path.hpp"
#include "gsb/reference.hpp"
#include "gsb/wire.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gsb {
namespace {

std::string hex64(uint64_t value) {
  std::ostringstream stream;
  stream << std::hex << std::setfill('0') << std::setw(16) << value;
  return stream.str();
}

std::string bboxJson(const BBox& bbox) {
  if (!bbox.valid) {
    return "null";
  }
  return "[" + std::to_string(bbox.min_x) + "," + std::to_string(bbox.min_y) +
         "," + std::to_string(bbox.max_x) + "," + std::to_string(bbox.max_y) +
         "]";
}

std::string maskJson(const MaskSummary& mask) {
  return "{\"width\":" + std::to_string(mask.width) +
         ",\"height\":" + std::to_string(mask.height) +
         ",\"valid_pixels\":" + std::to_string(mask.valid_pixels) +
         ",\"bbox\":" + bboxJson(mask.bbox) +
         ",\"digest\":\"" + hex64(mask.digest) + "\"}";
}

std::string flagsJson(const std::vector<std::string>& flags) {
  std::string out = "[";
  for (size_t i = 0; i < flags.size(); ++i) {
    if (i != 0) {
      out += ',';
    }
    out += '"';
    out += jsonEscape(flags[i]);
    out += '"';
  }
  out += ']';
  return out;
}

bool bboxWithinOne(const BBox& actual, const BBox& reference, int64_t& maximum) {
  maximum = 0;
  if (!actual.valid || !reference.valid) {
    return actual.valid == reference.valid;
  }
  maximum = std::max(
      {std::llabs(actual.min_x - reference.min_x),
       std::llabs(actual.min_y - reference.min_y),
       std::llabs(actual.max_x - reference.max_x),
       std::llabs(actual.max_y - reference.max_y)});
  return maximum <= 1;
}

RecordResult finalizePending(const PendingRecord& pending, const RunOptions& options) {
  RecordResult result;
  result.record_id = pending.record_id;
  result.metadata_count = pending.metadata_count;
  result.chunk_count = pending.chunk_count;
  result.duplicate_chunk_count = pending.duplicate_chunk_count;
  result.declared_points = pending.declared_points;
  result.received_bytes = pending.covered_bytes;

  if (pending.truncated) {
    result.state = RecordState::Incomplete;
    result.truncated = true;
    result.missing_bytes =
        pending.has_meta
            ? pending.total_path_bytes -
                  std::min<uint64_t>(pending.total_path_bytes,
                                     pending.covered_bytes)
            : 0;
    result.reason = "TRUNCATED_FRAME";
    result.reason_categories = {result.reason};
    return result;
  }
  if (!pending.has_meta) {
    result.state = RecordState::MissingMetadata;
    result.missing_bytes = 0;
    result.reason = "MISSING_METADATA";
    result.reason_categories = {result.reason};
    return result;
  }
  if (pending.conflicting_meta || pending.conflict) {
    result.state = RecordState::DuplicateConflict;
    result.missing_bytes = pending.total_path_bytes - pending.covered_bytes;
    result.reason = "CONFLICTING_FRAGMENTS";
    result.reason_categories = {result.reason};
    return result;
  }

  const uint64_t total = pending.total_path_bytes;
  result.missing_bytes = total - std::min<uint64_t>(total, pending.covered_bytes);
  if (pending.covered_bytes != total || pending.max_chunk_end != total) {
    result.state = RecordState::Incomplete;
    result.reason = "MISSING_FRAGMENTS";
    result.reason_categories = {result.reason};
    return result;
  }

  PathDecodeResult decoded = decodeAndRasterize(
      pending.bytes, pending.declared_points, options.canvas_width,
      options.canvas_height);
  result.state = decoded.state;
  result.complete = decoded.state == RecordState::Complete;
  result.metrics_reliable = decoded.geometry_reliable;
  result.has_mask = decoded.geometry_reliable;
  result.mask = decoded.mask;
  result.declared_points = decoded.stats.declared_points;
  result.actual_points = decoded.stats.actual_points;
  result.operations = decoded.stats.operations;
  result.subpaths = decoded.stats.subpaths;
  result.single_point_subpaths = decoded.stats.single_point_subpaths;
  result.empty_operations = decoded.stats.empty_operations;
  result.implicit_commands = decoded.stats.implicit_commands;
  result.closed_subpaths = decoded.stats.closed_subpaths;
  result.reason_categories = decoded.flags;

  switch (decoded.state) {
    case RecordState::Complete:
      result.reason = "DECODE_COMPLETE";
      break;
    case RecordState::EmptyOperation:
      result.reason = "EMPTY_OPERATION";
      break;
    case RecordState::SinglePointSubpath:
      result.reason = "SINGLE_POINT_SUBPATH";
      break;
    case RecordState::DeclaredPointMismatch:
      result.reason = "DECLARED_POINT_MISMATCH";
      break;
    case RecordState::InvalidPath:
      result.reason = decoded.detail.empty() ? "INVALID_PATH" : decoded.detail;
      result.has_mask = false;
      break;
    default:
      result.reason = "INVALID_PATH";
      result.has_mask = false;
      break;
  }
  if (result.reason_categories.empty() && decoded.state != RecordState::Complete) {
    result.reason_categories.push_back(result.reason);
  }
  return result;
}

void classify(RecordResult& result, const ReferenceMap& references,
              const Allowlist& allowlist) {
  const std::vector<std::string> decode_flags = result.reason_categories;
  const auto set_reason = [&](const std::string& reason) {
    result.reason = reason;
    result.reason_categories.clear();
    result.reason_categories.push_back(reason);
    for (const std::string& flag : decode_flags) {
      if (std::find(result.reason_categories.begin(), result.reason_categories.end(),
                    flag) == result.reason_categories.end()) {
        result.reason_categories.push_back(flag);
      }
    }
  };
  result.allowlisted = allowlist.count(result.record_id) != 0;
  const auto reference_it = references.find(result.record_id);
  const ReferenceRecord* reference =
      reference_it == references.end() ? nullptr : &reference_it->second;
  result.reference_present = reference != nullptr;

  if (reference != nullptr && result.has_mask && result.complete) {
    result.pixel_delta = static_cast<int64_t>(result.mask.valid_pixels) -
                         static_cast<int64_t>(reference->valid_pixels);
    result.pixel_match = std::llabs(result.pixel_delta) <= 3;

    if (result.has_mask && result.mask.bbox.valid && reference->bbox.valid) {
      result.bbox_left_delta = result.mask.bbox.min_x - reference->bbox.min_x;
      result.bbox_top_delta = result.mask.bbox.min_y - reference->bbox.min_y;
      result.bbox_right_delta = result.mask.bbox.max_x - reference->bbox.max_x;
      result.bbox_bottom_delta = result.mask.bbox.max_y - reference->bbox.max_y;
      int64_t maximum = 0;
      result.bbox_match =
          bboxWithinOne(result.mask.bbox, reference->bbox, maximum);
      result.bbox_delta = maximum;
    } else {
      result.bbox_match =
          result.has_mask && result.mask.bbox.valid == reference->bbox.valid;
      result.bbox_delta = result.bbox_match ? 0 : 1;
    }
    result.reproduction_match = result.pixel_match && result.bbox_match &&
                                (!reference->has_declared_state ||
                                 reference->declared_state == result.state);
  } else if (reference != nullptr) {
    result.state_match = !reference->has_declared_state ||
                         reference->declared_state == result.state;
  }

  const bool hard_error =
      result.state != RecordState::Complete && result.state != RecordState::EmptyOperation &&
      result.state != RecordState::SinglePointSubpath &&
      result.state != RecordState::DeclaredPointMismatch;
  if (hard_error) {
    result.conclusion = Conclusion::ReturnToStation;
    if (result.reason.empty()) {
      set_reason(recordStateName(result.state));
    }
    return;
  }
  if (result.state != RecordState::Complete) {
    result.conclusion = Conclusion::ReturnToStation;
    return;
  }

  if (result.allowlisted) {
    result.conclusion = Conclusion::Presentable;
    set_reason("ALLOWLIST_ACCEPTED");
    if (!result.reproduction_match) {
      result.reason_categories.push_back("ALLOWLIST_OVERRIDE");
    }
    return;
  }

  if (reference == nullptr) {
    result.conclusion = Conclusion::NeedsReview;
    set_reason("MISSING_REFERENCE");
    return;
  }
  if (reference->width != result.mask.width || reference->height != result.mask.height) {
    result.conclusion = Conclusion::NeedsReview;
    set_reason("REFERENCE_DIMENSION_MISMATCH");
    return;
  }

  if (result.pixel_match && result.bbox_match) {
    result.conclusion = Conclusion::Presentable;
    set_reason("MATCH");
  } else {
    result.conclusion = Conclusion::NeedsReview;
    if (!result.pixel_match && !result.bbox_match) {
      set_reason("PIXEL_AND_BBOX_MISMATCH");
    } else if (!result.pixel_match) {
      set_reason("PIXEL_COUNT_MISMATCH");
    } else {
      set_reason("BBOX_MISMATCH");
    }
  }
}

std::string resultLine(const RecordResult& record) {
  std::string out;
  out.reserve(1200);
  out += "{\"record_id\":" + std::to_string(record.record_id);
  out += ",\"state\":\"";
  out += recordStateName(record.state);
  out += "\",\"conclusion\":\"";
  out += conclusionName(record.conclusion);
  out += "\",\"reason\":\"";
  out += jsonEscape(record.reason);
  out += "\",\"reason_categories\":";
  out += flagsJson(record.reason_categories);
  out += ",\"complete\":";
  out += record.complete ? "true" : "false";
  out += ",\"truncated\":";
  out += record.truncated ? "true" : "false";
  out += ",\"metrics_reliable\":";
  out += record.metrics_reliable ? "true" : "false";
  out += ",\"allowlisted\":";
  out += record.allowlisted ? "true" : "false";
  out += ",\"reference_present\":";
  out += record.reference_present ? "true" : "false";
  out += ",\"reproduction_match\":";
  out += record.reproduction_match ? "true" : "false";
  out += ",\"pixel_match\":";
  out += record.pixel_match ? "true" : "false";
  out += ",\"bbox_match\":";
  out += record.bbox_match ? "true" : "false";
  out += ",\"state_match\":";
  out += record.state_match ? "true" : "false";
  out += ",\"metadata_count\":" + std::to_string(record.metadata_count);
  out += ",\"chunk_count\":" + std::to_string(record.chunk_count);
  out += ",\"duplicate_chunk_count\":" +
         std::to_string(record.duplicate_chunk_count);
  out += ",\"received_bytes\":" + std::to_string(record.received_bytes);
  out += ",\"missing_bytes\":" + std::to_string(record.missing_bytes);
  out += ",\"declared_points\":" + std::to_string(record.declared_points);
  out += ",\"actual_points\":" + std::to_string(record.actual_points);
  out += ",\"operations\":" + std::to_string(record.operations);
  out += ",\"subpaths\":" + std::to_string(record.subpaths);
  out += ",\"single_point_subpaths\":" +
         std::to_string(record.single_point_subpaths);
  out += ",\"empty_operations\":" + std::to_string(record.empty_operations);
  out += ",\"implicit_commands\":" + std::to_string(record.implicit_commands);
  out += ",\"closed_subpaths\":" + std::to_string(record.closed_subpaths);
  out += ",\"mask\":";
  out += record.has_mask ? maskJson(record.mask) : "null";
  out += ",\"pixel_delta\":" + std::to_string(record.pixel_delta);
  out += ",\"bbox_delta\":{\"left\":" + std::to_string(record.bbox_left_delta) +
         ",\"top\":" + std::to_string(record.bbox_top_delta) +
         ",\"right\":" + std::to_string(record.bbox_right_delta) +
         ",\"bottom\":" + std::to_string(record.bbox_bottom_delta) +
         ",\"max\":" + std::to_string(record.bbox_delta) + "}";
  out += "}\n";
  return out;
}

bool writeTextFile(const std::string& path, const std::string& contents,
                   std::string& error) {
  const std::string temporary = path + ".tmp";
  {
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) {
      error = "cannot create " + temporary;
      return false;
    }
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (!output) {
      error = "failed while writing " + temporary;
      return false;
    }
  }
  if (std::rename(temporary.c_str(), path.c_str()) != 0) {
    std::remove(temporary.c_str());
    error = "cannot replace " + path;
    return false;
  }
  return true;
}

}

uint64_t currentPeakRssKiB() {
  std::ifstream status("/proc/self/status");
  std::string line;
  while (std::getline(status, line)) {
    if (line.rfind("VmHWM:", 0) == 0) {
      std::istringstream stream(line.substr(6));
      uint64_t value = 0;
      stream >> value;
      return value;
    }
  }
  return 0;
}

bool runKernel(const std::string& stream_path, const std::string& reference_path,
               const std::string& allowlist_path, const RunOptions& options,
               RunResult& result, std::string& error) {
  return runKernel(std::vector<std::string>{stream_path}, reference_path,
                   allowlist_path, options, result, error);
}

bool runKernel(const std::vector<std::string>& stream_paths,
               const std::string& reference_path,
               const std::string& allowlist_path, const RunOptions& options,
               RunResult& result, std::string& error) {
  result = RunResult{};
  const auto started = std::chrono::steady_clock::now();

  ReferenceMap references;
  Allowlist allowlist;
  if (!reference_path.empty()) {
    if (!loadReferenceFile(reference_path, references, error)) {
      return false;
    }
  }
  if (!allowlist_path.empty()) {
    if (!loadAllowlistFile(allowlist_path, allowlist, error)) {
      return false;
    }
  }
  RunOptions effective_options = options;
  if (effective_options.auto_canvas && !references.empty()) {
    const auto first = references.begin();
    const uint32_t canvas_width = first->second.width;
    const uint32_t canvas_height = first->second.height;
    for (const auto& item : references) {
      if (item.second.width != canvas_width ||
          item.second.height != canvas_height) {
        error = "reference summaries disagree on mask dimensions";
        return false;
      }
    }
    effective_options.canvas_width = canvas_width;
    effective_options.canvas_height = canvas_height;
  }

  if (stream_paths.empty()) {
    error = "no input stream segment was provided";
    return false;
  }

  std::unordered_map<uint64_t, PendingRecord> pending;

  const auto ensure_pending = [&](uint64_t record_id) -> PendingRecord& {
    auto [it, inserted] = pending.try_emplace(record_id);
    if (inserted) {
      it->second.record_id = record_id;
    }
    return it->second;
  };

  const auto apply_chunk = [&](PendingRecord& record, uint32_t offset,
                               const uint8_t* bytes, uint32_t size,
                               uint64_t stream_offset) {
    if (!record.has_meta) {
      PathChunk chunk;
      chunk.offset = offset;
      chunk.bytes.assign(bytes, bytes + size);
      chunk.stream_offset = stream_offset;
      record.unordered_chunks.push_back(std::move(chunk));
      return;
    }
    const uint64_t end = static_cast<uint64_t>(offset) + size;
    if (end > record.total_path_bytes) {
      record.conflict = true;
      return;
    }
    if (size == 0) {
      return;
    }
    bool all_already_covered = true;
    bool overlap_conflict = false;
    for (uint32_t i = 0; i < size; ++i) {
      const uint64_t position = static_cast<uint64_t>(offset) + i;
      const uint64_t word_index = position >> 6u;
      const uint64_t bit = 1ull << (position & 63u);
      if ((record.coverage[static_cast<size_t>(word_index)] & bit) != 0) {
        if (record.bytes[static_cast<size_t>(position)] != bytes[i]) {
          overlap_conflict = true;
          break;
        }
      } else {
        all_already_covered = false;
      }
    }
    if (overlap_conflict) {
      record.conflict = true;
      return;
    }
    if (all_already_covered) {
      ++record.duplicate_chunk_count;
      return;
    }
    for (uint32_t i = 0; i < size; ++i) {
      const uint64_t position = static_cast<uint64_t>(offset) + i;
      const uint64_t word_index = position >> 6u;
      const uint64_t bit = 1ull << (position & 63u);
      uint64_t& word = record.coverage[static_cast<size_t>(word_index)];
      if ((word & bit) == 0) {
        word |= bit;
        ++record.covered_bytes;
      }
      record.bytes[static_cast<size_t>(position)] = bytes[i];
    }
    record.max_chunk_end = std::max(
        record.max_chunk_end, static_cast<uint32_t>(std::min<uint64_t>(
                                  end, std::numeric_limits<uint32_t>::max())));
  };

  const auto apply_meta = [&](PendingRecord& record, const Frame& frame) {
    ++record.metadata_count;
    const uint32_t total = frame.a;
    const uint32_t points = frame.b;
    if (total > kMaxRecordBytes) {
      record.conflicting_meta = true;
      return;
    }
    if (record.has_meta) {
      if (record.total_path_bytes != total || record.declared_points != points) {
        record.conflicting_meta = true;
      }
      return;
    }
    record.has_meta = true;
    record.total_path_bytes = total;
    record.declared_points = points;
    record.bytes.assign(total, 0);
    record.coverage.assign((static_cast<size_t>(total) + 63u) / 64u, 0);
    for (const PathChunk& chunk : record.unordered_chunks) {
      apply_chunk(record, chunk.offset, chunk.bytes.data(),
                  static_cast<uint32_t>(chunk.bytes.size()), chunk.stream_offset);
    }
    record.unordered_chunks.clear();
    record.unordered_chunks.shrink_to_fit();
    (void)frame;
  };

  FrameParser parser(
      [&](Frame&& frame) {
        ++result.summary.frame_count;
        PendingRecord& record = ensure_pending(frame.record_id);
        record.first_stream_offset =
            std::min(record.first_stream_offset, frame.stream_offset);
        record.last_stream_offset =
            std::max(record.last_stream_offset, frame.stream_offset);
        if (frame.type == FrameType::Metadata) {
          ++result.summary.metadata_frames;
          apply_meta(record, frame);
        } else {
          ++result.summary.chunk_frames;
          ++record.chunk_count;
          apply_chunk(record, frame.a, frame.payload.data(),
                      static_cast<uint32_t>(frame.payload.size()),
                      frame.stream_offset);
        }
      },
      [&](const FrameError& frame_error) {
        InputDiagnostic diagnostic;
        diagnostic.category = frame_error.category;
        diagnostic.detail = frame_error.detail;
        diagnostic.stream_offset = frame_error.stream_offset;
        diagnostic.record_id = frame_error.record_id;
        diagnostic.has_record_id = frame_error.has_record_id;
        result.diagnostics.push_back(diagnostic);
        if (frame_error.category == "TRAILING_TRUNCATED_FRAME") {
          if (frame_error.has_record_id) {
            PendingRecord& record = ensure_pending(frame_error.record_id);
            record.truncated = true;
            record.first_stream_offset =
                std::min(record.first_stream_offset, frame_error.stream_offset);
            record.last_stream_offset =
                std::max(record.last_stream_offset, frame_error.stream_offset);
          }
        }
      });

  std::vector<uint8_t> buffer(options.io_chunk_bytes == 0 ? 1024u * 1024u
                                                          : options.io_chunk_bytes);
  for (const std::string& stream_path : stream_paths) {
    std::ifstream input(stream_path, std::ios::binary);
    if (!input) {
      error = "cannot open stream " + stream_path;
      return false;
    }
    while (input) {
      input.read(reinterpret_cast<char*>(buffer.data()),
                 static_cast<std::streamsize>(buffer.size()));
      const std::streamsize count = input.gcount();
      if (count > 0) {
        result.summary.input_bytes += static_cast<uint64_t>(count);
        parser.feed(buffer.data(), static_cast<size_t>(count));
      }
    }
    if (!input.eof()) {
      error = "I/O error while reading " + stream_path;
      return false;
    }
  }
  parser.finish();

  result.summary.truncated_frames =
      static_cast<uint64_t>(std::count_if(result.diagnostics.begin(), result.diagnostics.end(),
                                         [](const InputDiagnostic& diagnostic) {
                                           return diagnostic.category == "TRAILING_TRUNCATED_FRAME";
                                         }));
  result.summary.records = pending.size();
  result.summary.reference_records = references.size();

  result.records.reserve(pending.size());
  for (const auto& item : pending) {
    result.records.push_back(finalizePending(item.second, effective_options));
  }
  pending.clear();
  std::sort(result.records.begin(), result.records.end(),
            [](const RecordResult& left, const RecordResult& right) {
              return left.record_id < right.record_id;
            });

  for (RecordResult& record : result.records) {
    classify(record, references, allowlist);
    if (record.complete) {
      ++result.summary.complete_records;
    } else {
      ++result.summary.incomplete_records;
    }
    if (record.conclusion == Conclusion::Presentable) {
      ++result.summary.presentable;
    } else if (record.conclusion == Conclusion::NeedsReview) {
      ++result.summary.needs_review;
    } else {
      ++result.summary.return_to_station;
    }
    if (record.allowlisted) {
      ++result.summary.allowlisted;
      if (record.conclusion != Conclusion::Presentable) {
        ++result.summary.allowlist_disagreements;
      }
    }
    if (record.reference_present && record.complete && record.has_mask) {
      ++result.summary.reproduction_checked;
      if (record.reproduction_match) {
        ++result.summary.reproduction_matched;
      }
      if (record.pixel_match) {
        ++result.summary.pixel_matched;
      }
      if (record.bbox_match) {
        ++result.summary.bbox_matched;
      }
    }
    if (record.reference_present) {
      if (const auto it = references.find(record.record_id);
          it != references.end() && it->second.has_declared_state) {
        ++result.summary.status_checked;
        if (!record.state_match) {
          ++result.summary.status_mismatches;
        }
      }
    }
  }
  result.summary.diagnostics = result.diagnostics.size();
  const auto finished = std::chrono::steady_clock::now();
  result.summary.elapsed_ms =
      std::chrono::duration<double, std::milli>(finished - started).count();
  result.summary.peak_rss_kib = currentPeakRssKiB();
  return true;
}

bool writeResultFiles(const std::string& records_path,
                      const std::string& summary_path,
                      const RunResult& result, std::string& error) {
  std::string records;
  records.reserve(result.records.size() * 800u + 1u);
  for (const RecordResult& record : result.records) {
    records += resultLine(record);
  }
  if (!writeTextFile(records_path, records, error)) {
    return false;
  }

  const RunSummary& summary = result.summary;
  const double match_ratio =
      summary.reproduction_checked == 0
          ? 1.0
          : static_cast<double>(summary.reproduction_matched) /
                static_cast<double>(summary.reproduction_checked);
  std::ostringstream output;
  output << "{\n";
  output << "  \"schema\": \"gsb-run-v1\",\n";
  output << "  \"input_bytes\": " << summary.input_bytes << ",\n";
  output << "  \"frame_count\": " << summary.frame_count << ",\n";
  output << "  \"metadata_frames\": " << summary.metadata_frames << ",\n";
  output << "  \"chunk_frames\": " << summary.chunk_frames << ",\n";
  output << "  \"records\": " << summary.records << ",\n";
  output << "  \"complete_records\": " << summary.complete_records << ",\n";
  output << "  \"incomplete_records\": " << summary.incomplete_records << ",\n";
  output << "  \"presentable\": " << summary.presentable << ",\n";
  output << "  \"needs_review\": " << summary.needs_review << ",\n";
  output << "  \"return_to_station\": " << summary.return_to_station << ",\n";
  output << "  \"allowlisted\": " << summary.allowlisted << ",\n";
  output << "  \"allowlist_disagreements\": " << summary.allowlist_disagreements << ",\n";
  output << "  \"reference_records\": " << summary.reference_records << ",\n";
  output << "  \"reproduction_checked\": " << summary.reproduction_checked << ",\n";
  output << "  \"reproduction_matched\": " << summary.reproduction_matched << ",\n";
  output << "  \"reproduction_match_ratio\": " << formatDouble(match_ratio) << ",\n";
  output << "  \"pixel_matched\": " << summary.pixel_matched << ",\n";
  output << "  \"bbox_matched\": " << summary.bbox_matched << ",\n";
  output << "  \"status_checked\": " << summary.status_checked << ",\n";
  output << "  \"status_mismatches\": " << summary.status_mismatches << ",\n";
  output << "  \"truncated_frames\": " << summary.truncated_frames << ",\n";
  output << "  \"diagnostics\": " << summary.diagnostics << ",\n";
  output << "  \"elapsed_ms\": " << formatDouble(summary.elapsed_ms) << ",\n";
  output << "  \"peak_rss_kib\": " << summary.peak_rss_kib << "\n";
  output << "}\n";
  return writeTextFile(summary_path, output.str(), error);
}

}
