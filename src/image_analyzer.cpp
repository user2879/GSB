#include "mycology/engine.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace mycology {
namespace {

constexpr std::uint32_t kMaxByteRegion = 255;

bool multiply_size(std::uint32_t width, std::uint32_t height,
                   std::size_t& product) noexcept {
  const std::uint64_t wide = static_cast<std::uint64_t>(width) *
                             static_cast<std::uint64_t>(height);
  if (wide > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    return false;
  }
  product = static_cast<std::size_t>(wide);
  return true;
}

}  // namespace

struct ImageAnalyzer::Impl {
  std::array<Histogram, kMaxByteRegion + 1> histograms;
  std::array<std::uint64_t, kMaxByteRegion + 1> effective{};
  std::vector<std::uint8_t> previously_touched;

  void begin_image() noexcept {
    for (const std::uint8_t region : previously_touched) {
      histograms[region].clear();
      effective[region] = 0;
    }
    previously_touched.clear();
  }
};

ImageAnalyzer::ImageAnalyzer() : impl_(new Impl()) {}
ImageAnalyzer::~ImageAnalyzer() { delete impl_; }

ImageAnalysisSummary ImageAnalyzer::analyze(const ImageInput& image,
                                            const RegionCallback& on_region,
                                            const InvalidCallback& on_invalid) {
  Impl& state = *impl_;
  state.begin_image();

  ImageAnalysisSummary summary;
  const auto report_image_invalid = [&](InvalidReason reason) {
    summary.image_judgeable = false;
    if (on_invalid) {
      InvalidRecordView invalid;
      invalid.shed_id = image.shed_id;
      invalid.batch_id = image.batch_id;
      invalid.image_id = image.image_id;
      invalid.sequence = image.sequence;
      invalid.region = 0;
      invalid.reason = reason;
      on_invalid(invalid);
    }
  };

  if (image.width == 0 || image.height == 0) {
    report_image_invalid(InvalidReason::InvalidDimensions);
    return summary;
  }

  std::size_t pixel_count = 0;
  if (!multiply_size(image.width, image.height, pixel_count)) {
    report_image_invalid(InvalidReason::SizeOverflow);
    return summary;
  }

  if (image.gray.size() != pixel_count || image.mask.size() != pixel_count) {
    report_image_invalid(InvalidReason::LengthMismatch);
    return summary;
  }

  const std::uint32_t valid_regions =
      std::min<std::uint32_t>(image.policy.region_count, kMaxByteRegion);
  const auto* gray = reinterpret_cast<const std::uint8_t*>(image.gray.data());
  const auto* mask = reinterpret_cast<const std::uint8_t*>(image.mask.data());

  std::array<bool, kMaxByteRegion + 1> invalid_region{};
  bool has_effective = false;

  if (valid_regions != 0) {
    for (std::size_t i = 0; i < pixel_count; ++i) {
      const std::uint8_t region = mask[i];
      if (region == 0) {
        continue;
      }
      if (region <= valid_regions) {
        Histogram& histogram = state.histograms[region];
        ++histogram.counts[gray[i]];
        ++state.effective[region];
        has_effective = true;
      } else {
        invalid_region[region] = true;
      }
    }
  } else {
    for (std::size_t i = 0; i < pixel_count; ++i) {
      const std::uint8_t region = mask[i];
      if (region != 0) {
        invalid_region[region] = true;
      }
    }
  }

  for (std::uint32_t region = 1; region <= kMaxByteRegion; ++region) {
    const std::uint64_t count = state.effective[region];
    if (count == 0) {
      continue;
    }
    state.previously_touched.push_back(static_cast<std::uint8_t>(region));

    ++summary.regions_present;
    summary.effective_pixels += count;
    Histogram& histogram = state.histograms[region];
    const AnomalyScore anomaly = score_histogram(histogram, image.policy.metric);

    RegionResultView result;
    result.shed_id = image.shed_id;
    result.batch_id = image.batch_id;
    result.image_id = image.image_id;
    result.sequence = image.sequence;
    result.width = image.width;
    result.height = image.height;
    result.region = region;
    result.policy = image.policy;
    result.effective_pixels = count;
    result.histogram = &histogram;
    result.anomaly = anomaly;

    if (count < image.policy.min_samples) {
      result.judgeable = false;
      result.decision = Decision::Unjudgeable;
      result.reason = InvalidReason::InsufficientSamples;
      ++summary.regions_insufficient;
      if (on_invalid) {
        InvalidRecordView invalid;
        invalid.shed_id = image.shed_id;
        invalid.batch_id = image.batch_id;
        invalid.image_id = image.image_id;
        invalid.sequence = image.sequence;
        invalid.region = region;
        invalid.reason = InvalidReason::InsufficientSamples;
        on_invalid(invalid);
      }
    } else {
      result.judgeable = true;
      result.reason = InvalidReason::None;
      const std::uint32_t threshold = std::min<std::uint32_t>(image.policy.threshold_ppm,
                                                              1000000u);
      if (anomaly.ppm >= threshold) {
        result.decision = Decision::Recheck;
      } else {
        result.decision = Decision::Clear;
      }
      ++summary.regions_judgeable;
    }

    if (on_region) {
      on_region(result);
    }
  }

  for (std::uint32_t region = 1; region <= kMaxByteRegion; ++region) {
    if (!invalid_region[region]) {
      continue;
    }
    ++summary.regions_out_of_range;
    if (on_invalid) {
      InvalidRecordView invalid;
      invalid.shed_id = image.shed_id;
      invalid.batch_id = image.batch_id;
      invalid.image_id = image.image_id;
      invalid.sequence = image.sequence;
      invalid.region = region;
      invalid.reason = InvalidReason::RegionOutOfRange;
      on_invalid(invalid);
    }
  }

  if (!has_effective) {
    // An all-background image has no partition to distribute. An image whose
    // only non-background ids are out of range already has explicit invalid
    // partition records; do not invent a second image-level record for it.
    if (summary.regions_out_of_range == 0) {
      report_image_invalid(InvalidReason::NoEffectivePixels);
    } else {
      summary.image_judgeable = false;
    }
  } else {
    summary.image_judgeable = true;
  }

  return summary;
}

}  // namespace mycology
