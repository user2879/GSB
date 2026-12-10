#include "bridge/table.hpp"

#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include "bridge/batch_loader.hpp"
#include "bridge/error.hpp"

namespace {

std::filesystem::path temp_file(const std::string& name,
                                const std::string& contents) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / name;
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << contents;
  return path;
}

}  // namespace

TEST(Table, ReadsGroupedQueryFile) {
  const auto path = temp_file(
      "bridge_query_test.csv",
      "batch,point_index,temperature,traffic,age\n"
      "B1,10,20.0,100.0,3.0\n"
      "B1,11,21.0,110.0,4.0\n"
      "B2,20,22.0,120.0,5.0\n");
  const bridge::TableSpec spec =
      bridge::TableSpec::scan(path.string(), bridge::TableRole::Query);
  ASSERT_EQ(spec.batch_count(), 2U);
  ASSERT_EQ(spec.batches()[0].batch_id, "B1");
  ASSERT_EQ(spec.batches()[0].point_count, 2U);
  ASSERT_EQ(spec.batches()[1].batch_id, "B2");

  bridge::TableCursor cursor(spec.batches()[0], spec.layout(),
                             bridge::TableRole::Query);
  bridge::TableRow row;
  std::string error;
  ASSERT_TRUE(cursor.next(row, error));
  EXPECT_EQ(row.point_id, 10U);
  EXPECT_DOUBLE_EQ(row.temperature, 20.0);
  ASSERT_TRUE(cursor.next(row, error));
  EXPECT_EQ(row.point_id, 11U);
  EXPECT_FALSE(cursor.next(row, error));
}

TEST(Table, ReadsSingleColumnReferenceAndHeaderlessQuery) {
  const auto query_path = temp_file(
      "bridge_query_headerless.csv", "20,100,3\n21,110,4\n");
  const auto reference_path =
      temp_file("bridge_reference_single.csv", "0.9\n0.8\n");
  const bridge::TableSpec query =
      bridge::TableSpec::scan(query_path.string(), bridge::TableRole::Query);
  const bridge::TableSpec reference = bridge::TableSpec::scan(
      reference_path.string(), bridge::TableRole::Reference);
  ASSERT_EQ(query.total_points(), 2U);
  ASSERT_EQ(reference.total_points(), 2U);

  bridge::TableCursor reference_cursor(reference.batches()[0],
                                       reference.layout(),
                                       bridge::TableRole::Reference);
  bridge::TableRow row;
  std::string error;
  ASSERT_TRUE(reference_cursor.next(row, error));
  EXPECT_TRUE(row.has_expected);
  EXPECT_DOUBLE_EQ(row.expected, 0.9);
}

TEST(Table, ReadsHeaderlessQueryWithStringBatchIds) {
  const auto path = temp_file(
      "bridge_query_headerless_batch_ids.csv",
      "B001,0,20.0,100.0,3.0\n"
      "B001,1,21.0,110.0,4.0\n");
  const bridge::TableSpec query =
      bridge::TableSpec::scan(path.string(), bridge::TableRole::Query);
  ASSERT_EQ(query.batch_count(), 1U);
  EXPECT_EQ(query.batches()[0].batch_id, "B001");
  EXPECT_EQ(query.batches()[0].point_count, 2U);
  EXPECT_FALSE(query.layout().has_header);
  EXPECT_EQ(query.layout().batch, 0);
  EXPECT_EQ(query.layout().point_id, 1);
  EXPECT_EQ(query.layout().temperature, 2);
}

TEST(Table, RejectsShortQueryRowWhenExpectedColumnIsPresent) {
  const auto path = temp_file(
      "bridge_query_short_expected.csv",
      "batch,point_index,temperature,traffic,age,reference\n"
      "B1,7,20.0,100.0,3.0\n");
  const bridge::TableSpec query =
      bridge::TableSpec::scan(path.string(), bridge::TableRole::Query);
  try {
    (void)bridge::load_query_batch(query.batches()[0], query.layout(), 1);
    FAIL() << "expected a short-row parse error";
  } catch (const bridge::AppError& error) {
    EXPECT_EQ(error.code(), bridge::ErrorCode::Parse);
    EXPECT_NE(std::string(error.what()).find("short query row"),
              std::string::npos);
  }
}

TEST(Table, RejectsHeaderlessReferenceWithoutCoefficientColumn) {
  const auto path = temp_file(
      "bridge_reference_without_coefficient.csv",
      "B1,1,20.0,100.0,3.0\n");
  try {
    (void)bridge::TableSpec::scan(path.string(), bridge::TableRole::Reference);
    FAIL() << "expected a missing-reference-column error";
  } catch (const bridge::AppError& error) {
    EXPECT_EQ(error.code(), bridge::ErrorCode::Parse);
    EXPECT_NE(std::string(error.what()).find("no coefficient column"),
              std::string::npos);
  }
}
