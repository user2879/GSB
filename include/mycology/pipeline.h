#ifndef MYCOLOGY_PIPELINE_H
#define MYCOLOGY_PIPELINE_H

#include "mycology/engine.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace mycology {

constexpr std::size_t kDefaultChunkBytes = 4u * 1024u * 1024u;
constexpr std::size_t kFixedInvalidDetailLimit = 64;

struct AnalyzeOptions {
  std::string output_dir;
  std::string input_label;
  std::size_t chunk_bytes = kDefaultChunkBytes;
  bool write_distributions_jsonl = true;
  bool trim_allocator_after_batch = true;
  bool use_mmap = false;
  bool use_read = false;
};

struct BatchSummary {
  bool ok = false;
  std::string error;
  std::string input;
  std::string output_dir;

  std::uint64_t input_bytes = 0;
  std::uint64_t image_records = 0;
  std::uint64_t image_records_judgeable = 0;
  std::uint64_t image_records_unjudgeable = 0;

  std::uint64_t partitions_present = 0;
  std::uint64_t partitions_judgeable = 0;
  std::uint64_t partitions_insufficient = 0;
  std::uint64_t partitions_out_of_range = 0;
  std::uint64_t partitions_unjudgeable = 0;
  std::uint64_t partition_records_total = 0;
  std::uint64_t recheck_true = 0;
  std::uint64_t recheck_false = 0;

  std::uint64_t invalid_records_total = 0;
  std::uint64_t image_level_invalid_records = 0;
  std::uint64_t invalid_details_written = 0;
  std::uint64_t invalid_details_truncated = 0;
  static constexpr std::uint64_t invalid_detail_limit = kFixedInvalidDetailLimit;

  std::uint64_t effective_pixels = 0;
  std::uint64_t distribution_records = 0;
  std::uint64_t distribution_hash = 0;
  std::uint64_t recheck_hash = 0;
  std::uint64_t invalid_hash = 0;

  double elapsed_ms = 0.0;
  std::uint64_t peak_rss_kib = 0;
  std::uint64_t current_rss_kib = 0;
  std::size_t chunk_bytes = kDefaultChunkBytes;
};

// A BatchProcessor is reusable across independent batches. Per-batch caches,
// interning tables, sorted lists and output buffers are destroyed at the end of
// each process call; only fixed-size analyzer scratch storage is retained.
class BatchProcessor {
 public:
  BatchProcessor();
  ~BatchProcessor();

  BatchProcessor(const BatchProcessor&) = delete;
  BatchProcessor& operator=(const BatchProcessor&) = delete;

  BatchSummary process_file(const std::string& input_path,
                            const AnalyzeOptions& options);

  BatchSummary process_bytes(const std::uint8_t* data, std::size_t size,
                             const AnalyzeOptions& options,
                             std::size_t feed_chunk_bytes = kDefaultChunkBytes);

 private:
  struct Impl;
  Impl* impl_;
};

std::uint64_t process_rss_kib() noexcept;
std::uint64_t peak_rss_kib() noexcept;

}  // namespace mycology

#endif  // MYCOLOGY_PIPELINE_H
