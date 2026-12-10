#include <gtest/gtest.h>

#include "foldrecode/batch.hpp"
#include "foldrecode/recode.hpp"
#include "foldrecode/report.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <random>
#include <string>
#include <unistd.h>
#include <vector>

using namespace foldrecode;

namespace {

std::vector<uint8_t> pack(const std::vector<uint32_t>& codes, uint32_t width) {
  std::vector<uint8_t> out(codes.size() * width);
  for (size_t i = 0; i < codes.size(); ++i) {
    uint32_t v = codes[i];
    for (uint32_t b = 0; b < width; ++b) {
      out[i * width + b] = static_cast<uint8_t>((v >> (8 * b)) & 0xFFu);
    }
  }
  return out;
}

std::vector<uint32_t> unpack(const std::vector<uint8_t>& bytes, uint32_t width) {
  std::vector<uint32_t> out(bytes.size() / width);
  for (size_t i = 0; i < out.size(); ++i) {
    uint32_t v = 0;
    for (uint32_t b = 0; b < width; ++b) {
      v |= static_cast<uint32_t>(bytes[i * width + b]) << (8 * b);
    }
    out[i] = v;
  }
  return out;
}

ColumnSpec base_spec(uint32_t width, uint64_t length) {
  ColumnSpec s;
  s.id = "col";
  s.width = width;
  s.out_width = width;
  s.length = length;
  return s;
}

}  // namespace

TEST(Recode, IdentityAndShuffle) {
  ColumnSpec s = base_spec(1, 8);
  s.dictionary = {0, 1, 2, 3};
  s.mapping = {{0, 0}, {1, 1}, {2, 2}, {3, 3}};
  std::vector<uint32_t> in = {0, 1, 2, 3, 3, 2, 1, 0};
  auto bytes = pack(in, 1);
  std::vector<uint8_t> out(bytes.size());
  ASSERT_TRUE(recode_column(s, bytes.data(), in.size(), out.data()).ok);
  EXPECT_EQ(unpack(out, 1), in);

  s.mapping = {{0, 3}, {1, 2}, {2, 1}, {3, 0}};
  ASSERT_TRUE(recode_column(s, bytes.data(), in.size(), out.data()).ok);
  EXPECT_EQ(unpack(out, 1), (std::vector<uint32_t>{3, 2, 1, 0, 0, 1, 2, 3}));
}

TEST(Recode, EmptyMapCopiesEveryPosition) {
  ColumnSpec s = base_spec(2, 6);
  s.dictionary = {0, 1, 2, 3};
  s.mapping.clear();
  std::vector<uint32_t> in = {3, 2, 1, 0, 2, 2};
  auto bytes = pack(in, 2);
  std::vector<uint8_t> out(bytes.size());
  auto err = recode_column(s, bytes.data(), in.size(), out.data());
  ASSERT_TRUE(err.ok);
  EXPECT_EQ(unpack(out, 2), in);
}

TEST(Recode, ManyToOneAndPartialPreserveOriginalOnMiss) {
  ColumnSpec s = base_spec(2, 8);
  s.dictionary = {0, 1, 2, 3, 4};
  s.mapping = {{0, 9}, {1, 9}, {2, 7}};  // 3 and 4 are unmapped
  std::vector<uint32_t> in = {0, 1, 2, 3, 4, 2, 0, 1};
  auto bytes = pack(in, 2);
  std::vector<uint8_t> out(bytes.size());
  auto err = recode_column(s, bytes.data(), in.size(), out.data());
  ASSERT_TRUE(err.ok);
  EXPECT_EQ(unpack(out, 2),
            (std::vector<uint32_t>{9, 9, 7, 3, 4, 7, 9, 9}));
}

TEST(Recode, FourByteCompactAndWideSpan) {
  ColumnSpec s = base_spec(4, 5);
  s.dictionary = {1000000000u, 1000000001u, 1000000002u, 4000000000u};
  s.mapping = {{1000000000u, 1}, {1000000001u, 2}, {1000000002u, 3},
               {4000000000u, 4}};
  std::vector<uint32_t> in = {1000000000u, 1000000002u, 4000000000u,
                              1000000001u, 1000000000u};
  auto bytes = pack(in, 4);
  std::vector<uint8_t> out(bytes.size());
  auto err = recode_column(s, bytes.data(), in.size(), out.data());
  ASSERT_TRUE(err.ok);
  EXPECT_EQ(unpack(out, 4), (std::vector<uint32_t>{1, 3, 4, 2, 1}));
}

TEST(Recode, RejectsMapEntryOutsideDictionary) {
  ColumnSpec s = base_spec(1, 2);
  s.dictionary = {0, 1};
  s.mapping = {{0, 0}, {9, 9}};
  std::vector<uint8_t> in = {0, 1}, out(2);
  auto err = recode_column(s, in.data(), 2, out.data());
  EXPECT_FALSE(err.ok);
  EXPECT_EQ(err.code, "E_MAP_ENTRY_MISSING");
}

TEST(Recode, ReportsSummaryQuantiles) {
  auto s = summarize_ns({1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
  EXPECT_EQ(s.calls, 10u);
  EXPECT_EQ(s.median_ns, 5u);
  EXPECT_EQ(s.p95_ns, 10u);
  EXPECT_EQ(s.p99_ns, 10u);
  EXPECT_EQ(s.max_ns, 10u);
}

TEST(Recode, RepeatedPooledCallsStayCorrect) {
  constexpr uint64_t length = 1u << 19;
  for (uint32_t width : {1u, 2u, 4u}) {
    ColumnSpec spec = base_spec(width, length);
    const uint32_t dictionary_size =
        width == 1 ? 256u : (width == 2 ? 65536u : 4096u);
    std::vector<uint32_t> input(static_cast<size_t>(length));
    std::mt19937 rng(0xC0FFEEu + width);
    for (uint64_t i = 0; i < length; ++i) {
      input[static_cast<size_t>(i)] = rng() % dictionary_size;
    }
    spec.dictionary.reserve(dictionary_size);
    spec.mapping.reserve(dictionary_size);
    for (uint32_t i = 0; i < dictionary_size; ++i) {
      spec.dictionary.push_back(i);
      spec.mapping.push_back({i, dictionary_size - 1 - i});
    }
    const auto packed = pack(input, width);
    std::vector<uint8_t> expected(packed.size());
    ASSERT_TRUE(recode_column(spec, packed.data(), input.size(),
                              expected.data()).ok);

    Recoder recoder;
    ASSERT_TRUE(Recoder::build(spec, &recoder).ok);
    std::vector<uint8_t> output(packed.size());
    for (int pass = 0; pass < 60; ++pass) {
      std::fill(output.begin(), output.end(), static_cast<uint8_t>(pass));
      recoder.apply(packed.data(), input.size(), output.data());
      ASSERT_EQ(output, expected) << "width=" << width << " pass=" << pass;
    }
  }
}

TEST(Batch, AcceptsCompactDictionaryAndTargetTable) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() /
                       ("foldrecode-test-" + std::to_string(::getpid()));
  fs::create_directories(dir);
  {
    const uint32_t values[] = {1001, 1002, 1003, 1000};
    std::ofstream data(dir / "data.bin", std::ios::binary);
    data.write(reinterpret_cast<const char*>(values), sizeof(values));
  }
  {
    std::ofstream manifest(dir / "batch.json");
    manifest << R"JSON({
      "columns": [{
        "id": "compact",
        "length": 4,
        "width": 4,
        "dictionary": {"first": 1000, "count": 4},
        "mapping": {"base": 1000, "targets": [10, 11, null, 13]},
        "data": "data.bin"
      }]
    })JSON";
  }
  BatchSpec batch;
  std::string error;
  ASSERT_TRUE(load_batch((dir / "batch.json").string(), &batch, &error)) << error;
  ASSERT_EQ(batch.columns.size(), 1u);
  const ColumnSpec& column = batch.columns[0];
  EXPECT_EQ(column.dictionary, (std::vector<uint32_t>{1000, 1001, 1002, 1003}));
  ASSERT_EQ(column.mapping.size(), 3u);
  EXPECT_EQ(column.mapping[0].old_code, 1000u);
  EXPECT_EQ(column.mapping[0].new_code, 10u);
  EXPECT_EQ(column.mapping[1].old_code, 1001u);
  EXPECT_EQ(column.mapping[1].new_code, 11u);
  EXPECT_EQ(column.mapping[2].old_code, 1003u);
  EXPECT_EQ(column.mapping[2].new_code, 13u);
  fs::remove_all(dir);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
