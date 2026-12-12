#include <gtest/gtest.h>

#include "rsdiag/io.hpp"
#include "rsdiag/json.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

using namespace rsdiag;

class TemporaryDirectory {
 public:
  TemporaryDirectory() {
    static int counter = 0;
    path_ = std::filesystem::temp_directory_path() /
            ("rsdiag-test-" + std::to_string(::getpid()) + "-" +
             std::to_string(counter++));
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

void write_file(const std::filesystem::path& path, const std::string& contents) {
  std::ofstream output(path, std::ios::binary);
  output << contents;
}

TEST(JsonTest, ParsesEscapesAndUnicode) {
  std::istringstream input(R"({"name":"G-\u4e2d","values":[1,2.5,-3e2],"ok":true})");
  JsonReader reader(input);
  const Json value = reader.read_value();
  ASSERT_TRUE(value.is_object());
  EXPECT_EQ(value.at("name").as_string(), "G-中");
  ASSERT_TRUE(value.at("values").is_array());
  EXPECT_DOUBLE_EQ(value.at("values").array()[1].as_double(), 2.5);
  EXPECT_TRUE(value.at("ok").as_bool());
}

TEST(JsonIoTest, StreamsJsonLinesWithoutLoadingWholeFile) {
  TemporaryDirectory directory;
  const auto path = directory.path() / "batches.ndjson";
  write_file(path,
             R"({"batch_id":"b1","subject_group":"G1","round":1,"requested_samples":1000,"accepted_values":[1,2,3]})"
             "\n"
             R"({"batch_id":"b2","subject_group":"G1","round":2,"requested_samples":1000,"accepted_values":[]})"
             "\n");
  std::vector<std::string> ids;
  std::vector<std::size_t> counts;
  stream_batches_file(path.string(), [&](BatchRecord&& batch) {
    ids.push_back(batch.batch_id);
    counts.push_back(batch.accepted_values.size());
  });
  ASSERT_EQ(ids.size(), 2u);
  EXPECT_EQ(ids[0], "b1");
  EXPECT_EQ(counts[0], 3u);
  EXPECT_EQ(ids[1], "b2");
  EXPECT_EQ(counts[1], 0u);
}

TEST(JsonIoTest, SupportsTopLevelArrayAndWrapper) {
  TemporaryDirectory directory;
  const auto array_path = directory.path() / "array.json";
  write_file(array_path,
             R"([{"batch_id":"a","subject_group":"G","requested_samples":10,"accepted_values":[4,5,6]},)"
             R"({"batch_id":"b","subject_group":"G","requested_samples":10,"accepted_values":[7]}])");
  auto batches = load_batches_file(array_path.string());
  ASSERT_EQ(batches.size(), 2u);
  EXPECT_EQ(batches[0].accepted_values.size(), 3u);

  const auto wrapper_path = directory.path() / "wrapper.json";
  write_file(wrapper_path,
             R"({"domain_min":0,"domain_max":120,"batches":[)"
             R"({"batch_id":"c","subject_group":"G","requested_samples":10,"accepted_values":[8,9,10]},)"
             R"({"batch_id":"d","subject_group":"G","requested_samples":10,"accepted_values":[11,12,13]}]})");
  batches = load_batches_file(wrapper_path.string());
  ASSERT_EQ(batches.size(), 2u);
  EXPECT_EQ(batches[0].batch_id, "c");
  EXPECT_EQ(batches[1].accepted_values.size(), 3u);
}

TEST(JsonIoTest, SupportsAcceptedValuesFileAndCountAlias) {
  TemporaryDirectory directory;
  const auto values_path = directory.path() / "values.txt";
  write_file(values_path, "[1, 2; 3]\n4 5\n");
  const auto batch_path = directory.path() / "batch.json";
  write_file(batch_path,
             R"({"batch_id":"external","group_id":"G9","trial_round":3,)"
             R"("requested":2500,"accepted":5,"accepted_samples_file":"values.txt"})");
  const auto batches = load_batches_file(batch_path.string());
  ASSERT_EQ(batches.size(), 1u);
  EXPECT_EQ(batches[0].subject_group, "G9");
  EXPECT_EQ(batches[0].round, 3);
  EXPECT_EQ(batches[0].requested_samples, 2500u);
  ASSERT_TRUE(batches[0].declared_accepted_count.has_value());
  EXPECT_EQ(*batches[0].declared_accepted_count, 5u);
  EXPECT_EQ(batches[0].accepted_values,
            (std::vector<double>{1.0, 2.0, 3.0, 4.0, 5.0}));
}

TEST(JsonIoTest, ReadsLedgerAliases) {
  TemporaryDirectory directory;
  const auto path = directory.path() / "ledger.jsonl";
  write_file(path,
             R"({"batch_id":"b1","acceptance_count":3,"rate":0.003,"center":5.5,)"
             R"("ci_low":4.5,"ci_high":6.5,"n_eff":3,"referenceable":false,)"
             R"("reason":"zero_acceptance"})"
             "\n");
  const auto ledger = load_ledger_file(path.string());
  ASSERT_EQ(ledger.size(), 1u);
  EXPECT_EQ(ledger[0].batch_id, "b1");
  ASSERT_TRUE(ledger[0].accepted_count.has_value());
  EXPECT_EQ(*ledger[0].accepted_count, 3u);
  ASSERT_TRUE(ledger[0].acceptance_rate.has_value());
  EXPECT_DOUBLE_EQ(*ledger[0].acceptance_rate, 0.003);
  ASSERT_TRUE(ledger[0].citable.has_value());
  EXPECT_FALSE(*ledger[0].citable);
  ASSERT_TRUE(ledger[0].reason_category.has_value());
  EXPECT_EQ(*ledger[0].reason_category, "zero_acceptance");
}

TEST(JsonIoTest, PolicyAliasesAndOverrides) {
  TemporaryDirectory directory;
  const auto path = directory.path() / "config.json";
  write_file(path,
             R"({"domain":{"min":-5,"max":130},"confidence":0.9,"min_n":25,)"
             R"("clamp_interval_to_domain":false})");
  const auto policy = load_policy_file(path.string());
  EXPECT_DOUBLE_EQ(policy.domain_min, -5.0);
  EXPECT_DOUBLE_EQ(policy.domain_max, 130.0);
  EXPECT_DOUBLE_EQ(policy.confidence_level, 0.9);
  EXPECT_EQ(policy.min_citable_effective_n, 25u);
  EXPECT_FALSE(policy.clamp_interval_to_domain);
}

TEST(JsonIoTest, ReadsLedgerMappingWithAliases) {
  TemporaryDirectory directory;
  const auto path = directory.path() / "ledger.json";
  write_file(path,
             R"({"batch-7":{"group_id":"G2","test_round":4,"n_accepted":9,)"
             R"("accept_rate":0.0009,"mean":53.5,"ci_lower":50.0,)"
             R"("ci_upper":57.0,"n_effective":9,"is_citable":false,)"
             R"("reason":"insufficient_n"}} )");
  const auto ledger = load_ledger_file(path.string());
  ASSERT_EQ(ledger.size(), 1u);
  EXPECT_EQ(ledger[0].batch_id, "batch-7");
  EXPECT_EQ(ledger[0].subject_group, "G2");
  ASSERT_TRUE(ledger[0].round.has_value());
  EXPECT_EQ(*ledger[0].round, 4);
  ASSERT_TRUE(ledger[0].accepted_count.has_value());
  EXPECT_EQ(*ledger[0].accepted_count, 9u);
  ASSERT_TRUE(ledger[0].citable.has_value());
  EXPECT_FALSE(*ledger[0].citable);
  ASSERT_TRUE(ledger[0].center.has_value());
  EXPECT_DOUBLE_EQ(*ledger[0].center, 53.5);
}

}  // namespace
