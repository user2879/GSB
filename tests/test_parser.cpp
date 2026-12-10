#include "seedlab/parser.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using namespace seedlab;

TEST(ParserTest, MapsChineseHeadersAndPercentReference) {
  std::map<std::string, std::string> kv;
  kv[normalize_key("批次编号")] = "B001";
  kv[normalize_key("累计保存天数")] = "12";
  kv[normalize_key("发芽计数")] = "7";
  kv[normalize_key("抽样粒数")] = "50";
  kv[normalize_key("测定温度档")] = "25";

  Observation observation = observation_from_kv(kv, "memory", 3);
  EXPECT_EQ(observation.batch_id, "B001");
  EXPECT_TRUE(observation.has_storage_days);
  EXPECT_EQ(observation.storage_days, 12);
  EXPECT_EQ(observation.germinated, 7);
  EXPECT_EQ(observation.sample_size, 50);
  EXPECT_EQ(observation.temperature, "25");

  std::map<std::string, std::string> ref_kv;
  ref_kv[normalize_key("batch_id")] = "B001";
  ref_kv[normalize_key("活力参考值")] = "82.5";
  ReferenceValue reference = reference_from_kv(ref_kv, "memory", 1);
  EXPECT_NEAR(reference.value, 0.825, 1e-12);
}

TEST(ParserTest, LoadsCsvAndDiscoversReference) {
  const fs::path directory =
      fs::temp_directory_path() / ("seedlab_parser_test_" + std::to_string(::getpid()));
  fs::create_directories(directory);
  const fs::path observations = directory / "observations.csv";
  {
    std::ofstream out(observations);
    out << "batch_id,storage_days,germinated_count,sample_size,temperature_band\n";
    out << "B1,1,8,10,20\n";
    out << "B1,2,9,10,20\n";
  }
  const fs::path reference = directory / "reference_values.csv";
  {
    std::ofstream out(reference);
    out << "batch_id,reference_value\n";
    out << "B1,0.85\n";
  }

  DiscoveredInputs discovered = discover_inputs({directory}, {});
  EXPECT_EQ(discovered.observations.size(), 1u);
  EXPECT_EQ(discovered.references.size(), 1u);

  LoadedData data = load_data(discovered.observations, discovered.references);
  ASSERT_EQ(data.observations.size(), 2u);
  EXPECT_EQ(data.observations[0].batch_id, "B1");
  EXPECT_EQ(data.observations[0].germinated, 8);
  ASSERT_EQ(data.references.size(), 1u);
  EXPECT_NEAR(data.references[0].value, 0.85, 1e-12);

  fs::remove_all(directory);
}

TEST(ParserTest, ParsesJsonMappingAndJsonlRows) {
  const fs::path directory =
      fs::temp_directory_path() / ("seedlab_json_test_" + std::to_string(::getpid()));
  fs::create_directories(directory);
  const fs::path jsonl = directory / "rows.jsonl";
  {
    std::ofstream out(jsonl);
    out << "{\"batch_id\":\"J1\",\"storage_days\":1,\"germinated_count\":1,\"sample_size\":2}\n";
    out << "{\"batch_id\":\"J1\",\"storage_days\":2,\"germinated_count\":2,\"sample_size\":2}\n";
  }
  const fs::path refs = directory / "reference.json";
  {
    std::ofstream out(refs);
    out << "{\"J1\": 1.0}\n";
  }

  DiscoveredInputs discovered = discover_inputs({directory}, {});
  LoadedData data = load_data(discovered.observations, discovered.references);
  ASSERT_EQ(data.observations.size(), 2u);
  EXPECT_EQ(data.observations[1].germinated, 2);
  ASSERT_EQ(data.references.size(), 1u);
  EXPECT_EQ(data.references[0].batch_id, "J1");
  EXPECT_DOUBLE_EQ(data.references[0].value, 1.0);
  fs::remove_all(directory);
}
