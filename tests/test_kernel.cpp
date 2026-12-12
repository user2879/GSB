#include "gsb/generator.hpp"
#include "gsb/kernel.hpp"
#include "gsb/path.hpp"
#include "gsb/wire.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace {

class TemporaryDirectory {
 public:
  TemporaryDirectory() {
    static std::atomic<unsigned> counter{0};
    path_ = std::filesystem::temp_directory_path() /
            ("gsb-test-" + std::to_string(getpid()) + "-" +
             std::to_string(counter.fetch_add(1)));
    std::filesystem::create_directories(path_);
  }
  ~TemporaryDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

std::string readFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  std::ostringstream stream;
  stream << input.rdbuf();
  return stream.str();
}

void writeBinary(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
}

std::vector<uint8_t> makeFrame(gsb::FrameType type, uint64_t record_id,
                               uint32_t a, uint32_t b,
                               const std::vector<uint8_t>& payload) {
  const uint32_t payload_crc = gsb::crc32(payload.data(), payload.size());
  const auto header = gsb::encodeFrameHeader(
      type, 0, record_id, static_cast<uint32_t>(payload.size()), a, b,
      payload_crc);
  std::vector<uint8_t> frame(header.begin(), header.end());
  frame.insert(frame.end(), payload.begin(), payload.end());
  return frame;
}

void appendOperation(std::vector<uint8_t>& path, gsb::PathOpcode opcode,
                     uint64_t count) {
  path.push_back(static_cast<uint8_t>(opcode));
  const auto encoded = gsb::encodeUnsignedVarint(count);
  path.insert(path.end(), encoded.begin(), encoded.end());
}

void appendPoint(std::vector<uint8_t>& path, int64_t x, int64_t y) {
  const auto px = gsb::encodeSignedVarint(x);
  const auto py = gsb::encodeSignedVarint(y);
  path.insert(path.end(), px.begin(), px.end());
  path.insert(path.end(), py.begin(), py.end());
}

struct Fixture {
  TemporaryDirectory directory;
  gsb::GenerateReport report;
  std::string error;
  bool ok = false;

  Fixture() {
    gsb::GenerateOptions options;
    options.profile = "smoke";
    options.out_dir = (directory.path() / "corpus").string();
    ok = gsb::generateCorpus(options, report, error);
  }
};

gsb::RunResult runAt(const Fixture& fixture, size_t chunk_size) {
  gsb::RunOptions options;
  options.io_chunk_bytes = chunk_size;
  gsb::RunResult result;
  std::string error;
  EXPECT_TRUE(gsb::runKernel(fixture.report.stream_path,
                             fixture.report.reference_path,
                             fixture.report.allowlist_path, options, result,
                             error))
      << error;
  return result;
}

const gsb::RecordResult& byId(const gsb::RunResult& result, uint64_t id) {
  const auto it = std::find_if(
      result.records.begin(), result.records.end(),
      [id](const gsb::RecordResult& record) { return record.record_id == id; });
  if (it == result.records.end()) {
    throw std::runtime_error("record not found");
  }
  return *it;
}

TEST(KernelTest, SmokeStatesAndConclusionsAreExplicit) {
  Fixture fixture;
  ASSERT_TRUE(fixture.ok) << fixture.error;
  const gsb::RunResult result = runAt(fixture, 1024);
  ASSERT_EQ(result.records.size(), 12u);
  EXPECT_EQ(byId(result, 1).state, gsb::RecordState::EmptyOperation);
  EXPECT_EQ(byId(result, 2).state, gsb::RecordState::SinglePointSubpath);
  EXPECT_EQ(byId(result, 3).state, gsb::RecordState::DeclaredPointMismatch);
  EXPECT_EQ(byId(result, 4).state, gsb::RecordState::Complete);
  EXPECT_GT(byId(result, 4).implicit_commands, 0u);
  EXPECT_EQ(byId(result, 10).state, gsb::RecordState::Incomplete);
  EXPECT_FALSE(byId(result, 10).has_mask);
  EXPECT_EQ(byId(result, 11).state, gsb::RecordState::MissingMetadata);
  EXPECT_EQ(byId(result, 12).state, gsb::RecordState::Incomplete);
  EXPECT_TRUE(byId(result, 12).truncated);
  EXPECT_EQ(byId(result, 12).reason, "TRUNCATED_FRAME");
  EXPECT_FALSE(byId(result, 12).has_mask);
  EXPECT_EQ(result.summary.allowlist_disagreements, 0u);
  EXPECT_EQ(result.summary.status_mismatches, 0u);
}

TEST(KernelTest, EveryReadChunkShapeProducesIdenticalRecordLines) {
  Fixture fixture;
  ASSERT_TRUE(fixture.ok) << fixture.error;
  gsb::RunResult expected = runAt(fixture, 1024);
  for (size_t chunk : {size_t{1}, size_t{2}, size_t{3}, size_t{17}, size_t{4096}}) {
    gsb::RunResult actual = runAt(fixture, chunk);
    ASSERT_EQ(actual.records.size(), expected.records.size());
    for (size_t i = 0; i < actual.records.size(); ++i) {
      EXPECT_EQ(actual.records[i].record_id, expected.records[i].record_id);
      EXPECT_EQ(actual.records[i].state, expected.records[i].state);
      EXPECT_EQ(actual.records[i].conclusion, expected.records[i].conclusion);
      EXPECT_EQ(actual.records[i].reason, expected.records[i].reason);
      EXPECT_EQ(actual.records[i].mask.valid_pixels,
                expected.records[i].mask.valid_pixels);
      EXPECT_EQ(actual.records[i].mask.digest, expected.records[i].mask.digest);
    }
  }
}

TEST(KernelTest, GeneratedLargeBatchMeetsReproductionAndAllowlistThresholds) {
  TemporaryDirectory directory;
  gsb::GenerateOptions options;
  options.profile = "small";
  options.records = 400;
  options.target_bytes = 2u * 1024u * 1024u;
  options.out_dir = (directory.path() / "corpus").string();
  gsb::GenerateReport report;
  std::string error;
  ASSERT_TRUE(gsb::generateCorpus(options, report, error)) << error;

  gsb::RunOptions run_options;
  run_options.io_chunk_bytes = 65536;
  gsb::RunResult result;
  ASSERT_TRUE(gsb::runKernel(report.stream_path, report.reference_path,
                             report.allowlist_path, run_options, result, error))
      << error;
  ASSERT_EQ(result.records.size(), 400u);
  EXPECT_EQ(result.summary.allowlist_disagreements, 0u);
  EXPECT_EQ(result.summary.status_mismatches, 0u);
  ASSERT_GT(result.summary.reproduction_checked, 0u);
  EXPECT_GE(static_cast<double>(result.summary.reproduction_matched) /
                static_cast<double>(result.summary.reproduction_checked),
            0.99);
  for (const auto& record : result.records) {
    EXPECT_FALSE(record.reason.empty());
    if (record.conclusion == gsb::Conclusion::NeedsReview) {
      EXPECT_TRUE(record.reference_present);
    }
  }
}

TEST(KernelTest, OutputFilesAreStableAcrossInvocations) {
  TemporaryDirectory directory;
  gsb::GenerateOptions options;
  options.profile = "smoke";
  options.out_dir = (directory.path() / "corpus").string();
  gsb::GenerateReport first_report;
  gsb::GenerateReport second_report;
  std::string error;
  ASSERT_TRUE(gsb::generateCorpus(options, first_report, error)) << error;
  options.out_dir = (directory.path() / "corpus2").string();
  ASSERT_TRUE(gsb::generateCorpus(options, second_report, error)) << error;
  EXPECT_EQ(readFile(first_report.stream_path), readFile(second_report.stream_path));
  EXPECT_EQ(readFile(first_report.reference_path), readFile(second_report.reference_path));
  EXPECT_EQ(readFile(first_report.allowlist_path), readFile(second_report.allowlist_path));
}

TEST(KernelTest, PhysicalSegmentCutsAreEquivalentToASingleStream) {
  Fixture fixture;
  ASSERT_TRUE(fixture.ok) << fixture.error;
  const gsb::RunResult baseline = runAt(fixture, 64);
  std::ifstream input(fixture.report.stream_path, std::ios::binary);
  const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)),
                                   std::istreambuf_iterator<char>());
  ASSERT_GT(bytes.size(), 100u);

  for (size_t cut : {size_t{1}, size_t{3}, size_t{17}, size_t{40}, size_t{41},
                     bytes.size() / 2u, bytes.size() - 3u}) {
    const auto left = fixture.directory.path() / ("left-" + std::to_string(cut));
    const auto right = fixture.directory.path() / ("right-" + std::to_string(cut));
    writeBinary(left, std::vector<uint8_t>(bytes.begin(), bytes.begin() + cut));
    writeBinary(right, std::vector<uint8_t>(bytes.begin() + cut, bytes.end()));

    gsb::RunOptions options;
    options.io_chunk_bytes = 7;
    gsb::RunResult result;
    std::string error;
    ASSERT_TRUE(gsb::runKernel({left.string(), right.string()},
                               fixture.report.reference_path,
                               fixture.report.allowlist_path, options, result,
                               error))
        << error;
    ASSERT_EQ(result.records.size(), baseline.records.size());
    for (size_t i = 0; i < result.records.size(); ++i) {
      EXPECT_EQ(result.records[i].record_id, baseline.records[i].record_id);
      EXPECT_EQ(result.records[i].state, baseline.records[i].state);
      EXPECT_EQ(result.records[i].reason, baseline.records[i].reason);
      EXPECT_EQ(result.records[i].mask.digest, baseline.records[i].mask.digest);
    }
  }
}

TEST(KernelTest, TailTruncationOverridesPreviouslyCompleteCoverage) {
  TemporaryDirectory directory;
  std::vector<uint8_t> path;
  appendOperation(path, gsb::PathOpcode::MoveAbsolute, 1);
  appendPoint(path, 1, 1);
  appendOperation(path, gsb::PathOpcode::LineAbsolute, 1);
  appendPoint(path, 8, 1);

  std::vector<uint8_t> stream = makeFrame(
      gsb::FrameType::Metadata, 1, static_cast<uint32_t>(path.size()), 2, {});
  const auto complete = makeFrame(gsb::FrameType::PathChunk, 1, 0, 0, path);
  stream.insert(stream.end(), complete.begin(), complete.end());
  auto truncated = makeFrame(gsb::FrameType::PathChunk, 1, 0, 0, path);
  truncated.resize(gsb::kFrameHeaderBytes + path.size() / 2u);
  stream.insert(stream.end(), truncated.begin(), truncated.end());

  const auto stream_path = directory.path() / "truncated.gsbv";
  writeBinary(stream_path, stream);

  gsb::RunOptions options;
  options.io_chunk_bytes = 7;
  gsb::RunResult result;
  std::string error;
  ASSERT_TRUE(gsb::runKernel(stream_path.string(), "", "", options, result,
                             error))
      << error;
  ASSERT_EQ(result.records.size(), 1u);
  EXPECT_EQ(result.records[0].state, gsb::RecordState::Incomplete);
  EXPECT_TRUE(result.records[0].truncated);
  EXPECT_EQ(result.records[0].reason, "TRUNCATED_FRAME");
  EXPECT_FALSE(result.records[0].complete);
  EXPECT_FALSE(result.records[0].has_mask);
}

}
