#include "bridge/config.hpp"

#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

namespace {

std::filesystem::path write_config(const std::string& name,
                                   const std::string& contents) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / name;
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << contents;
  return path;
}

bridge::Grid small_grid() {
  return bridge::Grid(bridge::Grid::Axes{std::vector<double>{0.0, 1.0},
                                         std::vector<double>{0.0, 1.0},
                                         std::vector<double>{0.0, 1.0}},
                      std::vector<double>(8, 1.0));
}

}  // namespace

TEST(Scope, RejectsAxisOutsideConfiguredRangeWithAxisAndValue) {
  const auto path = write_config(
      "bridge_scope_test.json",
      "{\"temperature_nodes\":[16,64],\"traffic_nodes\":[12,48],"
      "\"age_nodes\":[8,32],\"batch_points\":[1,10],\"batch_count\":[1,2]}");
  const bridge::ScopeConfig config = bridge::ScopeConfig::load(path.string());
  try {
    config.validate_grid(small_grid());
    FAIL() << "expected E_SCOPE";
  } catch (const bridge::AppError& error) {
    EXPECT_EQ(error.code(), bridge::ErrorCode::Scope);
    const std::string message = error.what();
    EXPECT_NE(message.find("E_SCOPE"), std::string::npos);
    EXPECT_NE(message.find("temperature"), std::string::npos);
    EXPECT_NE(message.find("value=2"), std::string::npos);
  }
}

TEST(Scope, LoadsCustomErrorPolicyAndCaps) {
  const auto path = write_config(
      "bridge_scope_policy.json",
      "{\"temperature_nodes\":[1,64],\"traffic_nodes\":[1,48],"
      "\"age_nodes\":[1,32],\"batch_points\":[1,1000000],"
      "\"batch_count\":[1,20],\"overlimit_cap\":123,"
      "\"tight_tolerance\":1e-7,\"loose_tolerance\":1e-4,"
      "\"tight_ratio\":0.9995,\"p95_limit_ms\":90,"
      "\"max_increment_mib\":48.5}");
  const bridge::ScopeConfig config = bridge::ScopeConfig::load(path.string());
  EXPECT_EQ(config.overlimit_cap, 123U);
  EXPECT_DOUBLE_EQ(config.error_policy.tight, 1e-7);
  EXPECT_DOUBLE_EQ(config.error_policy.loose, 1e-4);
  EXPECT_DOUBLE_EQ(config.error_policy.tight_ratio, 0.9995);
  EXPECT_DOUBLE_EQ(config.p95_limit_ms, 90.0);
  EXPECT_DOUBLE_EQ(config.max_increment_mib, 48.5);
}
