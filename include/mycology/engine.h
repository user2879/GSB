#ifndef MYCOLOGY_ENGINE_H
#define MYCOLOGY_ENGINE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace mycology {

constexpr std::size_t kGrayLevels = 256;

enum class Metric : std::uint32_t {
  Entropy = 0,
  Spread = 1,
  Collision = 2,
  Variance = 3,
  GrayRange = 4,
};

enum class InvalidReason : std::uint32_t {
  None = 0,
  InvalidDimensions = 1,
  SizeOverflow = 2,
  LengthMismatch = 3,
  NoEffectivePixels = 4,
  InsufficientSamples = 5,
  RegionOutOfRange = 6,
};

enum class Decision : std::uint8_t {
  Recheck = 1,
  Clear = 0,
  Unjudgeable = 2,
};

const char* metric_name(Metric metric) noexcept;
bool parse_metric(std::string_view name, Metric& out) noexcept;
const char* invalid_reason_name(InvalidReason reason) noexcept;

struct Histogram {
  std::array<std::uint64_t, kGrayLevels> counts{};

  std::uint64_t total() const noexcept;
  std::uint64_t maximum() const noexcept;
  void clear() noexcept;
};

struct Policy {
  std::uint32_t region_count = 0;
  std::uint32_t min_samples = 1;
  std::uint32_t threshold_ppm = 620000;
  Metric metric = Metric::Entropy;
};

struct ImageInput {
  std::string_view shed_id;
  std::string_view batch_id;
  std::string_view image_id;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  Policy policy;
  std::string_view gray;
  std::string_view mask;
  std::uint64_t sequence = 0;
};

struct AnomalyScore {
  double value = 0.0;
  std::uint32_t ppm = 0;
};

AnomalyScore score_histogram(const Histogram& histogram, Metric metric) noexcept;

struct RegionResultView {
  std::string_view shed_id;
  std::string_view batch_id;
  std::string_view image_id;
  std::uint64_t sequence = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t region = 0;
  Policy policy;
  std::uint64_t effective_pixels = 0;
  const Histogram* histogram = nullptr;
  bool judgeable = false;
  Decision decision = Decision::Unjudgeable;
  InvalidReason reason = InvalidReason::None;
  AnomalyScore anomaly;
};

struct InvalidRecordView {
  std::string_view shed_id;
  std::string_view batch_id;
  std::string_view image_id;
  std::uint64_t sequence = 0;
  // Region 0 denotes an image-level invalid record (for example a malformed
  // payload or an image containing no effective pixels).
  std::uint32_t region = 0;
  InvalidReason reason = InvalidReason::None;
};

struct ImageAnalysisSummary {
  bool image_judgeable = true;
  std::uint64_t regions_present = 0;
  std::uint64_t regions_judgeable = 0;
  std::uint64_t regions_insufficient = 0;
  std::uint64_t regions_out_of_range = 0;
  std::uint64_t effective_pixels = 0;
};

using RegionCallback = std::function<void(const RegionResultView&)>;
using InvalidCallback = std::function<void(const InvalidRecordView&)>;

// Reusable, deterministic per-image analyzer. No caller-visible state survives
// from one analyze() call to the next.
class ImageAnalyzer {
 public:
  ImageAnalyzer();
  ~ImageAnalyzer();

  ImageAnalyzer(const ImageAnalyzer&) = delete;
  ImageAnalyzer& operator=(const ImageAnalyzer&) = delete;

  ImageAnalysisSummary analyze(const ImageInput& image,
                               const RegionCallback& on_region,
                               const InvalidCallback& on_invalid);

 private:
  struct Impl;
  Impl* impl_;
};

struct DecoderOptions {
  std::size_t max_record_payload = 64u * 1024u * 1024u;
  bool allow_empty_stream = true;
};

struct DecoderStats {
  std::uint64_t bytes_received = 0;
  std::uint64_t records_decoded = 0;
  std::uint64_t largest_record_payload = 0;
  std::uint64_t declared_records = std::numeric_limits<std::uint64_t>::max();
};

class ParseError : public std::runtime_error {
 public:
  ParseError(std::uint64_t offset, const std::string& message);

  std::uint64_t offset() const noexcept { return offset_; }

 private:
  std::uint64_t offset_;
};

struct StreamCallbacks {
  std::function<void(const ImageInput&)> on_image;
};

// Decodes the MYCOBATCH/1 framing. feed() may be called with arbitrary byte
// boundaries. ImageInput views remain valid only for the duration of the
// callback.
class BatchStreamDecoder {
 public:
  explicit BatchStreamDecoder(DecoderOptions options = {});
  ~BatchStreamDecoder();

  BatchStreamDecoder(const BatchStreamDecoder&) = delete;
  BatchStreamDecoder& operator=(const BatchStreamDecoder&) = delete;

  void set_callbacks(StreamCallbacks callbacks);
  void feed(const std::uint8_t* data, std::size_t size);
  void feed(std::string_view bytes);
  void finish();
  void reset();

  const DecoderStats& stats() const noexcept;

 private:
  struct Impl;
  Impl* impl_;
};

constexpr std::size_t kBatchFileHeaderBytes = 32;
constexpr std::size_t kBatchRecordHeaderBytes = 80;

struct BatchHeaderInfo {
  std::uint32_t version = 1;
  std::uint64_t declared_records = std::numeric_limits<std::uint64_t>::max();
  std::uint32_t flags = 0;
};

// Convenience writer used by the sample generator and by callers exporting
// an in-process batch to the canonical stream format.
class BatchWriter {
 public:
  explicit BatchWriter(const std::string& path,
                       std::uint64_t declared_records =
                           std::numeric_limits<std::uint64_t>::max());
  ~BatchWriter();

  BatchWriter(const BatchWriter&) = delete;
  BatchWriter& operator=(const BatchWriter&) = delete;

  void append(const ImageInput& image);
  void close();

 private:
  struct Impl;
  Impl* impl_;
};

std::string format_anomaly(double value);

}  // namespace mycology

#endif  // MYCOLOGY_ENGINE_H
