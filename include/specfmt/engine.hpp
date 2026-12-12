#pragma once

#include "specfmt/format.hpp"
#include "specfmt/utf8.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace specfmt {

enum class LengthEndian { big, little };
enum class LengthMode { total, body };
enum class TagMode { numeric, ascii };

struct InputFile {
  std::string path;
  std::string batch_name;
  std::uint64_t bytes = 0;
};

struct EngineOptions {
  std::size_t chunk_size = 4u << 20;
  LengthEndian length_endian = LengthEndian::big;
  LengthMode length_mode = LengthMode::total;
  TagMode tag_mode = TagMode::numeric;
  std::uint32_t max_frame_bytes = 512u << 20;
  bool write_rejects = false;
};

struct CategorySample {
  bool present = false;
  std::uint32_t record_in_batch = 0;
  std::uint32_t global_record = 0;
  std::uint8_t field_id = 0;
  std::uint32_t field_offset = 0;
};

struct BatchStats {
  std::uint32_t id = 0;
  std::string name;
  std::string path;
  std::uint64_t bytes = 0;
  std::uint64_t first_global = 0;
  std::uint64_t records = 0;
  std::uint64_t complete_records = 0;
  std::uint64_t unfinished_records = 0;
  std::uint64_t complete_fields = 0;
  std::uint64_t valid_fields = 0;
  std::uint64_t invalid_fields = 0;
  std::uint64_t empty_fields = 0;
  std::uint64_t single_byte_fields = 0;
  std::uint64_t bom_prefixed_fields = 0;
  std::uint64_t partial_fields = 0;
  std::uint64_t missing_fields = 0;
  std::array<std::uint64_t, kCategoryCount> category_counts{};
  std::array<std::array<CategorySample, 3>, kCategoryCount> samples{};
  std::array<std::uint8_t, kCategoryCount> sample_count{};
};

struct RunSummary {
  std::uint64_t input_bytes = 0;
  std::uint64_t records = 0;
  std::uint64_t complete_records = 0;
  std::uint64_t unfinished_records = 0;
  std::uint64_t complete_fields = 0;
  std::uint64_t valid_fields = 0;
  std::uint64_t invalid_fields = 0;
  std::uint64_t empty_fields = 0;
  std::uint64_t single_byte_fields = 0;
  std::uint64_t bom_prefixed_fields = 0;
  std::uint64_t partial_fields = 0;
  std::uint64_t missing_fields = 0;
  std::array<std::uint64_t, kCategoryCount> category_counts{};
  double elapsed_seconds = 0.0;
  double throughput_mib_s = 0.0;
  std::uint64_t peak_rss_kib = 0;
  std::string out_dir;
};

bool discover_inputs(const std::vector<std::string>& paths,
                     std::vector<InputFile>& inputs,
                     std::string& error);

bool run_validation(const std::vector<InputFile>& inputs,
                    const std::string& out_dir,
                    const EngineOptions& options,
                    RunSummary& summary,
                    std::string& error);

std::uint64_t peak_rss_kib();

}  // namespace specfmt
