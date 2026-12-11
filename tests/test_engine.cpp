#include "mycology/engine.h"
#include "mycology/pipeline.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

namespace {

using namespace mycology;

struct TempTree {
  explicit TempTree(std::string name) {
    path = std::filesystem::temp_directory_path() /
           (std::move(name) + "-" + std::to_string(::getpid()));
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path);
  }
  ~TempTree() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
  std::filesystem::path path;
};

struct TestImage {
  std::string shed = "SHED-1";
  std::string batch = "BATCH-1";
  std::string image = "IMAGE-1";
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  Policy policy;
  std::vector<std::uint8_t> gray;
  std::vector<std::uint8_t> mask;

  ImageInput view(std::uint64_t sequence) const {
    ImageInput input;
    input.shed_id = shed;
    input.batch_id = batch;
    input.image_id = image;
    input.width = width;
    input.height = height;
    input.policy = policy;
    input.gray = std::string_view(reinterpret_cast<const char*>(gray.data()), gray.size());
    input.mask = std::string_view(reinterpret_cast<const char*>(mask.data()), mask.size());
    input.sequence = sequence;
    return input;
  }
};

std::vector<std::uint8_t> file_bytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

std::string file_text(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::vector<std::uint8_t> make_batch(const TempTree& tree,
                                     const std::vector<TestImage>& images,
                                     const std::string& name = "batch.gsb") {
  const auto path = tree.path / name;
  {
    BatchWriter writer(path.string(), images.size());
    for (std::size_t i = 0; i < images.size(); ++i) {
      writer.append(images[i].view(i));
    }
    writer.close();
  }
  return file_bytes(path);
}

TestImage fragmented_image() {
  TestImage image;
  image.width = 5;
  image.height = 4;
  image.policy.region_count = 3;
  image.policy.min_samples = 1;
  image.policy.threshold_ppm = 620000;
  image.gray = {
      10, 11, 12, 13, 14,
      20, 21, 22, 23, 24,
      30, 31, 32, 33, 34,
      40, 41, 42, 43, 44,
  };
  image.mask = {
      1, 0, 2, 2, 0,
      1, 1, 0, 2, 3,
      0, 3, 3, 0, 2,
      1, 0, 2, 3, 3,
  };
  return image;
}

std::map<std::uint32_t, Histogram> analyze_histograms(const TestImage& image,
                                                       ImageAnalysisSummary* summary = nullptr) {
  ImageAnalyzer analyzer;
  std::map<std::uint32_t, Histogram> result;
  const ImageAnalysisSummary local = analyzer.analyze(
      image.view(7),
      [&](const RegionResultView& region) { result[region.region] = *region.histogram; },
      [](const InvalidRecordView&) {});
  if (summary != nullptr) {
    *summary = local;
  }
  return result;
}

TEST(Analyzer, MergesFragmentedRegionsExactly) {
  const TestImage image = fragmented_image();
  ImageAnalysisSummary summary;
  const auto histograms = analyze_histograms(image, &summary);

  ASSERT_EQ(histograms.size(), 3u);
  EXPECT_EQ(summary.regions_present, 3u);
  EXPECT_EQ(summary.regions_judgeable, 3u);
  EXPECT_EQ(summary.effective_pixels, 14u);

  const Histogram& r1 = histograms.at(1);
  EXPECT_EQ(r1.counts[10], 1u);
  EXPECT_EQ(r1.counts[20], 1u);
  EXPECT_EQ(r1.counts[21], 1u);
  EXPECT_EQ(r1.counts[40], 1u);
  EXPECT_EQ(r1.total(), 4u);

  const Histogram& r2 = histograms.at(2);
  EXPECT_EQ(r2.counts[12], 1u);
  EXPECT_EQ(r2.counts[13], 1u);
  EXPECT_EQ(r2.counts[23], 1u);
  EXPECT_EQ(r2.counts[34], 1u);
  EXPECT_EQ(r2.counts[42], 1u);
  EXPECT_EQ(r2.total(), 5u);

  const Histogram& r3 = histograms.at(3);
  EXPECT_EQ(r3.counts[24], 1u);
  EXPECT_EQ(r3.counts[31], 1u);
  EXPECT_EQ(r3.counts[32], 1u);
  EXPECT_EQ(r3.counts[43], 1u);
  EXPECT_EQ(r3.counts[44], 1u);
  EXPECT_EQ(r3.total(), 5u);
}

TEST(Analyzer, FlatAndSinglePixelRegionsRemainExplicit) {
  TestImage image;
  image.width = 4;
  image.height = 2;
  image.policy.region_count = 2;
  image.policy.min_samples = 2;
  image.policy.threshold_ppm = 620000;
  image.gray = {42, 42, 42, 7, 9, 9, 9, 9};
  image.mask = {1, 1, 1, 0, 2, 0, 0, 0};

  ImageAnalyzer analyzer;
  std::map<std::uint32_t, RegionResultView> views;
  std::vector<InvalidRecordView> invalid;
  const ImageAnalysisSummary summary = analyzer.analyze(
      image.view(0),
      [&](const RegionResultView& view) { views[view.region] = view; },
      [&](const InvalidRecordView& view) { invalid.push_back(view); });

  ASSERT_EQ(views.size(), 2u);
  EXPECT_TRUE(views.at(1).judgeable);
  EXPECT_EQ(views.at(1).decision, Decision::Clear);
  EXPECT_EQ(views.at(1).anomaly.ppm, 0u);
  EXPECT_FALSE(views.at(2).judgeable);
  EXPECT_EQ(views.at(2).decision, Decision::Unjudgeable);
  EXPECT_EQ(views.at(2).reason, InvalidReason::InsufficientSamples);
  EXPECT_EQ(views.at(2).effective_pixels, 1u);

  ASSERT_EQ(invalid.size(), 1u);
  EXPECT_EQ(invalid[0].image_id, "IMAGE-1");
  EXPECT_EQ(invalid[0].region, 2u);
  EXPECT_EQ(invalid[0].reason, InvalidReason::InsufficientSamples);
  EXPECT_EQ(summary.regions_insufficient, 1u);
}

TEST(Analyzer, ReportsLengthMismatchAndBackgroundAsImageLevelInvalid) {
  ImageAnalyzer analyzer;
  TestImage image;
  image.width = 4;
  image.height = 4;
  image.policy.region_count = 2;
  image.policy.min_samples = 1;
  image.gray.assign(15, 12);  // deliberately one byte short
  image.mask.assign(16, 1);
  std::vector<InvalidRecordView> invalid;
  const auto summary = analyzer.analyze(
      image.view(0), [](const RegionResultView&) {},
      [&](const InvalidRecordView& view) { invalid.push_back(view); });
  EXPECT_FALSE(summary.image_judgeable);
  ASSERT_EQ(invalid.size(), 1u);
  EXPECT_EQ(invalid[0].region, 0u);
  EXPECT_EQ(invalid[0].reason, InvalidReason::LengthMismatch);

  invalid.clear();
  image.gray.assign(16, 0);
  image.mask.assign(16, 0);
  const auto background = analyzer.analyze(
      image.view(1), [](const RegionResultView&) {},
      [&](const InvalidRecordView& view) { invalid.push_back(view); });
  EXPECT_FALSE(background.image_judgeable);
  ASSERT_EQ(invalid.size(), 1u);
  EXPECT_EQ(invalid[0].reason, InvalidReason::NoEffectivePixels);
}

TEST(Analyzer, OutOfRangeIdsAreExplicitAndDoNotHideValidFragments) {
  TestImage image;
  image.width = 8;
  image.height = 1;
  image.policy.region_count = 2;
  image.policy.min_samples = 1;
  image.gray = {1, 2, 3, 4, 5, 6, 7, 8};
  image.mask = {1, 7, 2, 7, 9, 2, 1, 9};

  ImageAnalyzer analyzer;
  std::map<std::uint32_t, Histogram> histograms;
  std::vector<InvalidRecordView> invalid;
  const auto summary = analyzer.analyze(
      image.view(0),
      [&](const RegionResultView& view) { histograms[view.region] = *view.histogram; },
      [&](const InvalidRecordView& view) { invalid.push_back(view); });

  ASSERT_EQ(histograms.size(), 2u);
  EXPECT_EQ(histograms.at(1).total(), 2u);
  EXPECT_EQ(histograms.at(2).total(), 2u);
  ASSERT_EQ(invalid.size(), 2u);
  EXPECT_EQ(invalid[0].region, 7u);
  EXPECT_EQ(invalid[1].region, 9u);
  EXPECT_EQ(summary.regions_out_of_range, 2u);
  EXPECT_TRUE(summary.image_judgeable);
}

TEST(Metric, EntropySeparatesFlatFromBroadDistributions) {
  Histogram flat;
  flat.counts[128] = 1000;
  const AnomalyScore flat_score = score_histogram(flat, Metric::Entropy);
  EXPECT_DOUBLE_EQ(flat_score.value, 0.0);
  EXPECT_EQ(flat_score.ppm, 0u);

  Histogram broad;
  for (std::size_t i = 0; i < kGrayLevels; ++i) broad.counts[i] = 1000;
  const AnomalyScore broad_score = score_histogram(broad, Metric::Entropy);
  EXPECT_GT(broad_score.value, 0.9999);
  EXPECT_EQ(broad_score.ppm, 1000000u);

  Histogram concentrated;
  concentrated.counts[0] = 400;
  concentrated.counts[1] = 600;
  const AnomalyScore concentrated_score = score_histogram(concentrated, Metric::Entropy);
  EXPECT_LT(concentrated_score.value, 0.2);
  EXPECT_LT(concentrated_score.value, broad_score.value);
}

TEST(Decoder, ArbitraryByteBoundariesYieldIdenticalRecords) {
  TempTree tree("myco-decoder");
  TestImage a = fragmented_image();
  a.image = "A";
  a.gray.resize(20, 0);
  a.mask.resize(20, 0);
  for (std::size_t i = 0; i < 20; ++i) a.mask[i] = static_cast<std::uint8_t>((i % 3) + 1);

  TestImage b;
  b.image = "B";
  b.width = 64;
  b.height = 64;
  b.policy.region_count = 9;
  b.policy.min_samples = 1;
  b.gray.resize(64 * 64);
  b.mask.resize(64 * 64);
  for (std::size_t i = 0; i < b.gray.size(); ++i) {
    b.gray[i] = static_cast<std::uint8_t>((i * 37) & 0xff);
    b.mask[i] = static_cast<std::uint8_t>(i % 10);
  }

  const auto bytes = make_batch(tree, {a, b});
  std::vector<std::string> baseline;
  for (const std::size_t chunk : {std::size_t{1}, std::size_t{2}, std::size_t{7},
                                  std::size_t{31}, std::size_t{80}, bytes.size()}) {
    BatchStreamDecoder decoder;
    std::vector<std::string> got;
    decoder.set_callbacks(StreamCallbacks{[&](const ImageInput& image) {
      std::string digest;
      digest.reserve(image.gray.size() + image.mask.size() + 128);
      digest += image.shed_id;
      digest.push_back('\0');
      digest += image.batch_id;
      digest.push_back('\0');
      digest += image.image_id;
      digest.push_back('\0');
      digest += std::to_string(image.width) + "x" + std::to_string(image.height) + ":";
      digest += std::to_string(image.policy.region_count) + ":";
      digest += std::to_string(image.policy.min_samples) + ":";
      digest += std::to_string(image.policy.threshold_ppm) + ":";
      digest += std::to_string(static_cast<unsigned>(image.policy.metric)) + ":";
      digest.append(image.gray.data(), image.gray.size());
      digest.append(image.mask.data(), image.mask.size());
      got.push_back(std::move(digest));
    }});
    for (std::size_t offset = 0; offset < bytes.size(); offset += chunk) {
      const std::size_t take = std::min(chunk, bytes.size() - offset);
      decoder.feed(bytes.data() + offset, take);
    }
    decoder.finish();
    ASSERT_EQ(decoder.stats().records_decoded, 2u) << "chunk=" << chunk;
    if (baseline.empty()) {
      baseline = got;
    } else {
      EXPECT_EQ(got, baseline) << "chunk=" << chunk;
    }
  }
}

struct BatchRun {
  BatchSummary summary;
  std::map<std::string, std::string> files;
};

BatchRun run_bytes(BatchProcessor& processor, const std::vector<std::uint8_t>& bytes,
                   const std::filesystem::path& output, std::size_t chunk) {
  AnalyzeOptions options;
  options.output_dir = output.string();
  options.input_label = "memory";
  options.chunk_bytes = chunk;
  BatchRun run;
  run.summary = processor.process_bytes(bytes.data(), bytes.size(), options, chunk);
  for (const char* name : {"regions.jsonl", "recheck.tsv", "recheck_grouped.tsv",
                           "daily_recheck.tsv", "unjudgeable.tsv"}) {
    run.files[name] = file_text(output / name);
  }
  return run;
}

std::vector<TestImage> stable_corpus() {
  std::vector<TestImage> images;
  TestImage flat;
  flat.image = "FLAT";
  flat.shed = "SHED-A";
  flat.width = 32;
  flat.height = 16;
  flat.policy = Policy{4, 1, 620000, Metric::Entropy};
  flat.gray.assign(32 * 16, 99);
  flat.mask.assign(32 * 16, 1);
  images.push_back(flat);

  TestImage broad;
  broad.image = "BROAD";
  broad.shed = "SHED-A";
  broad.width = 32;
  broad.height = 16;
  broad.policy = Policy{4, 1, 620000, Metric::Entropy};
  broad.gray.resize(32 * 16);
  broad.mask.resize(32 * 16);
  for (std::size_t i = 0; i < broad.gray.size(); ++i) {
    broad.gray[i] = static_cast<std::uint8_t>((i * 73 + (i >> 3)) & 0xff);
    broad.mask[i] = static_cast<std::uint8_t>(1 + (i % 4));
  }
  images.push_back(broad);

  TestImage low;
  low.image = "LOW";
  low.shed = "SHED-B";
  low.width = 8;
  low.height = 8;
  low.policy = Policy{4, 16, 620000, Metric::Entropy};
  low.gray.assign(64, 13);
  low.mask.assign(64, 0);
  low.mask[0] = 2;
  low.mask[1] = 2;
  low.mask[2] = 3;
  images.push_back(low);

  TestImage background;
  background.image = "BACKGROUND";
  background.shed = "SHED-B";
  background.width = 8;
  background.height = 8;
  background.policy = Policy{4, 16, 620000, Metric::Entropy};
  background.gray.assign(64, 0);
  background.mask.assign(64, 0);
  images.push_back(background);
  return images;
}

TEST(Pipeline, ChunkBoundariesDoNotChangeAnyLogicalOutput) {
  TempTree tree("myco-pipeline");
  const auto bytes = make_batch(tree, stable_corpus());
  BatchProcessor processor;
  const BatchRun baseline = run_bytes(processor, bytes, tree.path / "out-a", 1);
  ASSERT_TRUE(baseline.summary.ok) << baseline.summary.error;
  EXPECT_EQ(baseline.summary.image_records, 4u);
  EXPECT_EQ(baseline.summary.image_records_judgeable +
                baseline.summary.image_records_unjudgeable,
            baseline.summary.image_records);
  EXPECT_EQ(baseline.summary.partition_records_total,
            baseline.summary.partitions_judgeable +
                baseline.summary.partitions_unjudgeable);
  EXPECT_EQ(baseline.summary.distribution_records,
            baseline.summary.partitions_present);

  for (const std::size_t chunk : {std::size_t{2}, std::size_t{37}, std::size_t{257},
                                  std::size_t{4096}, bytes.size()}) {
    const BatchRun run = run_bytes(processor, bytes, tree.path / ("out-" + std::to_string(chunk)),
                                   chunk);
    ASSERT_TRUE(run.summary.ok) << run.summary.error;
    EXPECT_EQ(run.summary.distribution_hash, baseline.summary.distribution_hash);
    EXPECT_EQ(run.summary.recheck_hash, baseline.summary.recheck_hash);
    EXPECT_EQ(run.summary.invalid_hash, baseline.summary.invalid_hash);
    EXPECT_EQ(run.summary.image_records, baseline.summary.image_records);
    EXPECT_EQ(run.summary.partition_records_total,
              baseline.summary.partition_records_total);
    for (const auto& item : baseline.files) {
      EXPECT_EQ(run.files.at(item.first), item.second) << "file=" << item.first;
    }
  }
}

TEST(Pipeline, InvalidDetailsAreCountedButOutputIsTruncated) {
  TempTree tree("myco-invalid");
  TestImage image;
  image.image = "MANY-BAD-REGIONS";
  image.width = 200;
  image.height = 1;
  image.policy = Policy{1, 1, 620000, Metric::Entropy};
  image.gray.assign(200, 55);
  image.mask.resize(200);
  for (std::size_t i = 0; i < 200; ++i) image.mask[i] = static_cast<std::uint8_t>(i + 1);

  const auto bytes = make_batch(tree, {image});
  BatchProcessor processor;
  AnalyzeOptions options;
  options.output_dir = (tree.path / "out").string();
  const BatchSummary summary = processor.process_bytes(bytes.data(), bytes.size(), options, 11);
  ASSERT_TRUE(summary.ok) << summary.error;
  EXPECT_EQ(summary.partitions_out_of_range, 199u);
  EXPECT_EQ(summary.invalid_records_total, 199u);
  EXPECT_EQ(summary.invalid_details_written, kFixedInvalidDetailLimit);
  EXPECT_EQ(summary.invalid_details_truncated, 199u - kFixedInvalidDetailLimit);
  EXPECT_EQ(summary.partition_records_total, 200u);

  const std::string text = file_text(tree.path / "out" / "unjudgeable.tsv");
  const std::size_t header_newline = text.find('\n');
  ASSERT_NE(header_newline, std::string::npos);
  const std::size_t footer = text.rfind("# truncated");
  ASSERT_NE(footer, std::string::npos);
  const std::string rows = text.substr(header_newline + 1, footer - header_newline - 1);
  const auto row_count = static_cast<std::size_t>(
      std::count(rows.begin(), rows.end(), '\n'));
  EXPECT_EQ(row_count, kFixedInvalidDetailLimit);
  EXPECT_NE(text.find("# truncated\t135"), std::string::npos);
}

TEST(Pipeline, RecheckFileIsScoreOrderedInsideEachShed) {
  TempTree tree("myco-order");
  std::vector<TestImage> images;
  for (int i = 0; i < 30; ++i) {
    TestImage image;
    image.image = "ORDER-" + std::to_string(i);
    image.shed = "SHED-X";
    image.batch = "BATCH-" + std::to_string(i % 3);
    image.width = 16;
    image.height = 16;
    image.policy = Policy{4, 1, 620000, Metric::Entropy};
    image.gray.resize(16 * 16);
    image.mask.resize(16 * 16);
    for (std::size_t p = 0; p < image.gray.size(); ++p) {
      image.gray[p] = static_cast<std::uint8_t>((p * (i + 3) + i * 19) & 0xff);
      image.mask[p] = static_cast<std::uint8_t>(1 + (p % 4));
    }
    images.push_back(std::move(image));
  }
  const auto bytes = make_batch(tree, images);
  BatchProcessor processor;
  AnalyzeOptions options;
  options.output_dir = (tree.path / "out").string();
  const auto summary = processor.process_bytes(bytes.data(), bytes.size(), options, 4096);
  ASSERT_TRUE(summary.ok) << summary.error;

  std::ifstream in(tree.path / "out" / "recheck.tsv");
  std::string line;
  ASSERT_TRUE(std::getline(in, line));
  std::string previous_shed;
  double previous_score = 2.0;
  while (std::getline(in, line)) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true) {
      const std::size_t tab = line.find('\t', start);
      fields.push_back(line.substr(start, tab == std::string::npos ? std::string::npos
                                                                   : tab - start));
      if (tab == std::string::npos) break;
      start = tab + 1;
    }
    ASSERT_GE(fields.size(), 10u);
    const double score = std::stod(fields[5]);
    if (fields[1] == previous_shed) {
      EXPECT_LE(score, previous_score + 1e-12);
    }
    previous_shed = fields[1];
    previous_score = score;
  }
}

TEST(Pipeline, AnalyzerScratchAndProcessorDoNotLeakBetweenBatches) {
  TestImage a = fragmented_image();
  a.shed = "A";
  a.image = "A";
  TestImage b;
  b.shed = "B";
  b.image = "B";
  b.width = 7;
  b.height = 3;
  b.policy = Policy{5, 1, 620000, Metric::Entropy};
  b.gray = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21};
  b.mask = {5, 0, 1, 2, 3, 4, 5, 1, 2, 3, 4, 0, 5, 1, 2, 3, 4, 5, 1, 2, 3};

  ImageAnalyzer analyzer;
  std::map<std::uint32_t, Histogram> first;
  std::map<std::uint32_t, Histogram> second;
  std::map<std::uint32_t, Histogram> third;
  analyzer.analyze(a.view(0),
                   [&](const RegionResultView& r) { first[r.region] = *r.histogram; },
                   [](const InvalidRecordView&) {});
  analyzer.analyze(b.view(1),
                   [&](const RegionResultView& r) { second[r.region] = *r.histogram; },
                   [](const InvalidRecordView&) {});
  analyzer.analyze(a.view(2),
                   [&](const RegionResultView& r) { third[r.region] = *r.histogram; },
                   [](const InvalidRecordView&) {});
  EXPECT_EQ(first.size(), third.size());
  for (const auto& item : first) {
    EXPECT_EQ(item.second.counts, third.at(item.first).counts);
  }
  EXPECT_EQ(second.size(), 5u);

  TempTree tree("myco-state");
  const auto bytes = make_batch(tree, {a}, "a.gsb");
  const auto more = make_batch(tree, {b}, "b.gsb");
  BatchProcessor processor;
  const BatchRun baseline = run_bytes(processor, bytes, tree.path / "baseline", 17);
  const BatchRun other = run_bytes(processor, more, tree.path / "other", 19);
  const BatchRun repeated = run_bytes(processor, bytes, tree.path / "repeated", 23);
  ASSERT_TRUE(baseline.summary.ok);
  ASSERT_TRUE(other.summary.ok);
  ASSERT_TRUE(repeated.summary.ok);
  EXPECT_EQ(repeated.summary.distribution_hash, baseline.summary.distribution_hash);
  EXPECT_EQ(repeated.summary.recheck_hash, baseline.summary.recheck_hash);
  EXPECT_EQ(repeated.summary.invalid_hash, baseline.summary.invalid_hash);
  for (const auto& item : baseline.files) {
    EXPECT_EQ(repeated.files.at(item.first), item.second);
  }
}

TEST(Pipeline, SingleImageAndSingle64By64BatchWork) {
  TempTree tree("myco-single");
  TestImage image;
  image.image = "ONLY";
  image.width = 64;
  image.height = 64;
  image.policy = Policy{1, 1, 620000, Metric::Entropy};
  image.gray.resize(64 * 64);
  image.mask.assign(64 * 64, 1);
  for (std::size_t i = 0; i < image.gray.size(); ++i) {
    image.gray[i] = static_cast<std::uint8_t>((i * 29) & 0xff);
  }
  const auto bytes = make_batch(tree, {image});
  BatchProcessor processor;
  AnalyzeOptions options;
  options.output_dir = (tree.path / "out").string();
  const auto summary = processor.process_bytes(bytes.data(), bytes.size(), options, 1);
  ASSERT_TRUE(summary.ok) << summary.error;
  EXPECT_EQ(summary.image_records, 1u);
  EXPECT_EQ(summary.partitions_judgeable, 1u);
  EXPECT_EQ(summary.distribution_records, 1u);
}

TEST(Decoder, TruncatedStreamFailsExplicitly) {
  TempTree tree("myco-trunc");
  TestImage image = fragmented_image();
  const auto bytes = make_batch(tree, {image});
  BatchStreamDecoder decoder;
  decoder.set_callbacks(StreamCallbacks{[](const ImageInput&) {}});
  decoder.feed(bytes.data(), bytes.size() - 1);
  EXPECT_THROW(decoder.finish(), ParseError);
}

}  // namespace
