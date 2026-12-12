#include "specfmt/engine.hpp"
#include "specfmt/format.hpp"
#include "specfmt/utf8.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include <unistd.h>

namespace fs = std::filesystem;

namespace {

int failures = 0;
int checks = 0;

void fail(const char* file, int line, const std::string& message) {
  ++failures;
  std::cerr << file << ':' << line << ": " << message << '\n';
}

#define CHECK(condition)                                                     \
  do {                                                                       \
    ++checks;                                                                \
    if (!(condition)) fail(__FILE__, __LINE__, "CHECK failed: " #condition); \
  } while (false)

#define CHECK_EQ(actual, expected)                                           \
  do {                                                                       \
    ++checks;                                                                \
    const auto a_ = (actual);                                                \
    const auto e_ = (expected);                                              \
    if (!(a_ == e_)) {                                                       \
      std::ostringstream oss;                                                \
      oss << "CHECK_EQ failed: " #actual " = " << a_ << ", expected " << e_; \
      fail(__FILE__, __LINE__, oss.str());                                   \
    }                                                                        \
  } while (false)

std::string big_endian_frame(std::uint8_t tag, std::string_view body) {
  const std::uint32_t length = static_cast<std::uint32_t>(body.size() + 5);
  std::string frame;
  frame.push_back(static_cast<char>((length >> 24) & 0xff));
  frame.push_back(static_cast<char>((length >> 16) & 0xff));
  frame.push_back(static_cast<char>((length >> 8) & 0xff));
  frame.push_back(static_cast<char>(length & 0xff));
  frame.push_back(static_cast<char>(tag));
  frame.append(body.data(), body.size());
  return frame;
}

void check_utf8(std::string_view bytes, specfmt::Category expected,
                std::uint32_t offset) {
  specfmt::Utf8Validator validator;
  validator.feed(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
  validator.finish();
  CHECK_EQ(static_cast<int>(validator.category()), static_cast<int>(expected));
  if (expected != specfmt::Category::none) {
    CHECK_EQ(validator.error_offset(), offset);
  }
}

struct ReferenceUtf8 {
  specfmt::Category category = specfmt::Category::none;
  std::uint32_t offset = 0;
};

ReferenceUtf8 reference_utf8(const std::vector<std::uint8_t>& bytes) {
  ReferenceUtf8 result;
  const auto fail = [&](specfmt::Category category, std::size_t offset) {
    result.category = category;
    result.offset = static_cast<std::uint32_t>(offset);
    return result;
  };
  for (std::size_t i = 0; i < bytes.size();) {
    const std::uint8_t lead = bytes[i];
    if (lead < 0x80) {
      ++i;
      continue;
    }
    if (lead >= 0x80 && lead <= 0xbf) {
      return fail(specfmt::Category::orphan_continuation, i);
    }
    if (lead == 0xc0 || lead == 0xc1) {
      return fail(specfmt::Category::overlong, i);
    }
    if (lead >= 0xf5 && lead <= 0xf7) {
      return fail(specfmt::Category::out_of_range, i);
    }
    std::size_t continuations = 0;
    std::uint8_t first_low = 0x80;
    std::uint8_t first_high = 0xbf;
    specfmt::Category first_low_error = specfmt::Category::invalid_continuation;
    specfmt::Category first_high_error = specfmt::Category::invalid_continuation;
    if (lead >= 0xc2 && lead <= 0xdf) {
      continuations = 1;
    } else if (lead == 0xe0) {
      continuations = 2;
      first_low = 0xa0;
      first_low_error = specfmt::Category::overlong;
    } else if ((lead >= 0xe1 && lead <= 0xec) ||
               (lead >= 0xee && lead <= 0xef)) {
      continuations = 2;
    } else if (lead == 0xed) {
      continuations = 2;
      first_high = 0x9f;
      first_high_error = specfmt::Category::surrogate;
    } else if (lead == 0xf0) {
      continuations = 3;
      first_low = 0x90;
      first_low_error = specfmt::Category::overlong;
    } else if (lead >= 0xf1 && lead <= 0xf3) {
      continuations = 3;
    } else if (lead == 0xf4) {
      continuations = 3;
      first_high = 0x8f;
      first_high_error = specfmt::Category::out_of_range;
    } else {
      return fail(specfmt::Category::invalid_lead, i);
    }
    for (std::size_t j = 1; j <= continuations; ++j) {
      if (i + j >= bytes.size()) {
        return fail(specfmt::Category::truncated, i);
      }
      const std::uint8_t next = bytes[i + j];
      const bool continuation = next >= 0x80 && next <= 0xbf;
      if (!continuation) {
        return fail(specfmt::Category::invalid_continuation, i);
      }
      if (j == 1 && next < first_low) return fail(first_low_error, i);
      if (j == 1 && next > first_high) return fail(first_high_error, i);
    }
    i += continuations + 1;
  }
  return result;
}

void check_randomized_utf8() {
  std::mt19937_64 rng(0x8f3a91d2ull);
  const std::array<std::string_view, 18> fragments = {
      "a", "Z", "0", " ", "é", "物种", "🌿", "\xc2\x80", "\xdf\xbf",
      "\xe0\xa0\x80", "\xed\x9f\xbf", "\xf0\x90\x80\x80", "\xc0\xaf",
      "\xed\xa0\x80", "\x80", "\xe1\x80\x41", "\xf4\x90\x80\x80", "\xfe"};
  for (int trial = 0; trial < 12000; ++trial) {
    std::vector<std::uint8_t> bytes;
    const int pieces = static_cast<int>(rng() % 12);
    bytes.reserve(static_cast<std::size_t>(pieces) * 8);
    for (int i = 0; i < pieces; ++i) {
      if ((rng() & 3) == 0) {
        bytes.push_back(static_cast<std::uint8_t>(rng()));
      } else {
        const std::string_view fragment =
            fragments[static_cast<std::size_t>(rng() % fragments.size())];
        bytes.insert(bytes.end(), fragment.begin(), fragment.end());
      }
    }

    specfmt::Utf8Validator validator;
    std::size_t offset = 0;
    while (offset < bytes.size()) {
      const std::size_t take = std::min<std::size_t>(
          bytes.size() - offset, static_cast<std::size_t>((rng() % 65) + 1));
      validator.feed(bytes.data() + offset, take);
      offset += take;
    }
    validator.finish();
    const ReferenceUtf8 expected = reference_utf8(bytes);
    CHECK_EQ(static_cast<int>(validator.category()),
             static_cast<int>(expected.category));
    CHECK_EQ(validator.error_offset(), expected.offset);
  }
}

void test_utf8_categories() {
  check_utf8("plain ascii", specfmt::Category::none, 0);
  check_utf8("物种名", specfmt::Category::none, 0);
  check_utf8("\xf0\x9f\x8c\xbf", specfmt::Category::none, 0);
  check_utf8("\xef\xbb\xbf标本", specfmt::Category::none, 0);
  check_utf8("\xe0\xa0\x80", specfmt::Category::none, 0);
  check_utf8("\xed\x9f\xbf", specfmt::Category::none, 0);
  check_utf8("\xf4\x8f\xbf\xbf", specfmt::Category::none, 0);
  check_utf8("物种名产地备注", specfmt::Category::none, 0);
  check_utf8("物种名产地备注\x80", specfmt::Category::orphan_continuation, 21);

  check_utf8("ok\xe6\x9f", specfmt::Category::truncated, 2);
  check_utf8("ok\xe2\x82", specfmt::Category::truncated, 2);
  check_utf8("ok\xf0\x9f\x8c", specfmt::Category::truncated, 2);
  check_utf8("\xc0\xaf", specfmt::Category::overlong, 0);
  check_utf8("ab\xe0\x80\xaf", specfmt::Category::overlong, 2);
  check_utf8("ab\xf0\x80\x80\xaf", specfmt::Category::overlong, 2);
  check_utf8("ab\xed\xa0\x80", specfmt::Category::surrogate, 2);
  check_utf8("ab\x80x", specfmt::Category::orphan_continuation, 2);
  check_utf8("\xe1\x80\x41", specfmt::Category::invalid_continuation, 0);
  check_utf8("ab\xf4\x90\x80\x80", specfmt::Category::out_of_range, 2);
  check_utf8("ab\xf5\x80\x80\x80", specfmt::Category::out_of_range, 2);
  check_utf8("ab\xfe", specfmt::Category::invalid_lead, 2);
}

struct RunOutput {
  std::vector<specfmt::RecordResult> rows;
  specfmt::RunSummary summary;
};

std::vector<specfmt::InputFile> input_files(const fs::path& dir) {
  std::vector<std::string> paths{dir.string()};
  std::vector<specfmt::InputFile> inputs;
  std::string error;
  if (!specfmt::discover_inputs(paths, inputs, error)) {
    fail(__FILE__, __LINE__, "discover_inputs: " + error);
  }
  return inputs;
}

RunOutput run(const fs::path& input, const fs::path& out, std::size_t chunk,
              bool no_rejects = true) {
  RunOutput output;
  specfmt::EngineOptions options;
  options.chunk_size = chunk;
  options.write_rejects = !no_rejects;
  std::string error;
  auto inputs = input_files(input);
  if (!specfmt::run_validation(inputs, out.string(), options, output.summary, error)) {
    fail(__FILE__, __LINE__, "run_validation: " + error);
    return output;
  }
  std::ifstream in(out / "records.bin", std::ios::binary);
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                  std::istreambuf_iterator<char>());
  CHECK(bytes.size() >= specfmt::kResultHeaderSize);
  std::uint32_t version = 0;
  std::uint32_t row_size = 0;
  std::uint64_t count = 0;
  std::uint32_t batches = 0;
  CHECK(specfmt::decode_result_header(bytes.data(), version, row_size, count,
                                      batches));
  std::size_t offset = specfmt::kResultHeaderSize;
  for (std::uint64_t i = 0; i < count; ++i) {
    specfmt::RecordResult decoded;
    std::size_t consumed = 0;
    CHECK(specfmt::decode_compact_record(bytes.data() + offset,
                                         bytes.size() - offset, consumed, decoded));
    CHECK(consumed != 0);
    decoded.global_index = static_cast<std::uint32_t>(i);
    offset += consumed;
    output.rows.push_back(decoded);
  }
  return output;
}

bool same_rows(const std::vector<specfmt::RecordResult>& a,
               const std::vector<specfmt::RecordResult>& b,
               bool ignore_batch) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i].global_index != b[i].global_index || a[i].status != b[i].status ||
        a[i].missing_mask != b[i].missing_mask ||
        a[i].complete_fields != b[i].complete_fields) {
      return false;
    }
    if (!ignore_batch && (a[i].batch_id != b[i].batch_id ||
                          a[i].record_in_batch != b[i].record_in_batch)) {
      return false;
    }
    for (int f = 0; f < specfmt::kFieldCount; ++f) {
      const auto& x = a[i].fields[f];
      const auto& y = b[i].fields[f];
      if (x.verdict != y.verdict || x.boundary != y.boundary ||
          x.category != y.category || x.length != y.length || x.offset != y.offset) {
        return false;
      }
    }
  }
  return true;
}

void write_file(const fs::path& path, std::string_view bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  CHECK(static_cast<bool>(out));
}

void test_engine_boundaries_and_split() {
  const fs::path root =
      fs::temp_directory_path() / ("specfmt-tests-" + std::to_string(::getpid()));
  std::error_code ec;
  fs::remove_all(root, ec);
  fs::create_directories(root / "whole", ec);
  fs::create_directories(root / "split", ec);

  std::string stream;
  stream += big_endian_frame(1, "");
  stream += big_endian_frame(2, "x");
  stream += big_endian_frame(3, "\xef\xbb\xbf产地");
  stream += big_endian_frame(4, "abc");
  stream += big_endian_frame(1, "物种");
  stream += big_endian_frame(2, "ab\x80");
  stream += big_endian_frame(3, "\xed\xa0\x80");
  stream += big_endian_frame(4, "\xe1\x80\x41");

  // A final unfinished record with a partial collector frame.
  stream += big_endian_frame(1, "尾部");
  stream += big_endian_frame(2, "昆明");
  stream += big_endian_frame(3, "备注");
  const std::uint32_t declared = 5 + 32;
  stream.push_back(static_cast<char>((declared >> 24) & 0xff));
  stream.push_back(static_cast<char>((declared >> 16) & 0xff));
  stream.push_back(static_cast<char>((declared >> 8) & 0xff));
  stream.push_back(static_cast<char>(declared & 0xff));
  stream.push_back(4);
  stream += "abcd";

  write_file(root / "whole" / "batch.spf", stream);
  const std::array<std::size_t, 11> cuts = {
      0, 1, 4, 5, 9, 17, 31, 52, 83, 119, stream.size()};
  std::size_t part = 0;
  for (std::size_t i = 1; i < cuts.size(); ++i) {
    if (cuts[i] <= cuts[i - 1]) continue;
    write_file(root / "split" / ("part-" + std::to_string(part++) + ".bin"),
               std::string_view(stream).substr(cuts[i - 1], cuts[i] - cuts[i - 1]));
  }

  RunOutput one = run(root / "whole", root / "out-1", 1);
  RunOutput large = run(root / "whole", root / "out-large", 1u << 20);
  RunOutput split = run(root / "split", root / "out-split", 3);
  CHECK_EQ(one.rows.size(), 3u);
  CHECK_EQ(one.summary.unfinished_records, 1u);
  CHECK(same_rows(one.rows, large.rows, false));
  CHECK(same_rows(one.rows, split.rows, true));

  CHECK_EQ(static_cast<int>(one.rows[0].status),
           static_cast<int>(specfmt::RecordStatus::complete));
  CHECK_EQ(static_cast<int>(one.rows[0].fields[0].boundary),
           static_cast<int>(specfmt::Boundary::empty));
  CHECK_EQ(static_cast<int>(one.rows[0].fields[1].boundary),
           static_cast<int>(specfmt::Boundary::single_byte));
  CHECK_EQ(static_cast<int>(one.rows[0].fields[2].boundary),
           static_cast<int>(specfmt::Boundary::bom_prefixed));
  CHECK_EQ(static_cast<int>(one.rows[0].fields[3].verdict),
           static_cast<int>(specfmt::Verdict::valid));

  CHECK_EQ(static_cast<int>(one.rows[1].fields[1].category),
           static_cast<int>(specfmt::Category::orphan_continuation));
  CHECK_EQ(one.rows[1].fields[1].offset, 2u);
  CHECK_EQ(static_cast<int>(one.rows[1].fields[2].category),
           static_cast<int>(specfmt::Category::surrogate));
  CHECK_EQ(static_cast<int>(one.rows[1].fields[3].category),
           static_cast<int>(specfmt::Category::invalid_continuation));

  CHECK_EQ(static_cast<int>(one.rows[2].status),
           static_cast<int>(specfmt::RecordStatus::unfinished_tail));
  CHECK_EQ(static_cast<int>(one.rows[2].fields[3].verdict),
           static_cast<int>(specfmt::Verdict::unfinished));
  CHECK_EQ(static_cast<int>(one.rows[2].fields[3].boundary),
           static_cast<int>(specfmt::Boundary::partial));
  CHECK_EQ(one.rows[2].fields[3].length, 4u);

  std::uint64_t sum = 0;
  for (int i = 1; i < specfmt::kCategoryCount; ++i) {
    sum += one.summary.category_counts[i];
  }
  CHECK_EQ(sum, one.summary.invalid_fields);
  CHECK_EQ(one.summary.empty_fields, 1u);
  CHECK_EQ(one.summary.single_byte_fields, 1u);
  CHECK_EQ(one.summary.bom_prefixed_fields, 1u);
  CHECK_EQ(one.summary.partial_fields, 1u);

  fs::remove_all(root, ec);
}

void test_serialization() {
  specfmt::RecordResult input;
  input.global_index = 123;
  input.batch_id = 4;
  input.record_in_batch = 99;
  input.status = specfmt::RecordStatus::unfinished_tail;
  input.missing_mask = 0x08;
  input.complete_fields = 3;
  input.fields[0] = {specfmt::Verdict::valid, specfmt::Boundary::empty,
                     static_cast<std::uint8_t>(specfmt::Category::none), 0, 0, 0};
  input.fields[1] = {specfmt::Verdict::invalid, specfmt::Boundary::bom_prefixed,
                     static_cast<std::uint8_t>(specfmt::Category::surrogate), 0,
                     17, 3};
  input.fields[2] = {specfmt::Verdict::valid, specfmt::Boundary::single_byte,
                     static_cast<std::uint8_t>(specfmt::Category::none), 0, 1, 0};
  input.fields[3] = {specfmt::Verdict::unfinished, specfmt::Boundary::partial,
                     static_cast<std::uint8_t>(specfmt::Category::none), 0, 4, 0};
  std::uint8_t row[specfmt::kCompactRecordMaxBytes];
  const std::size_t row_size = specfmt::encode_compact_record(input, row);
  specfmt::RecordResult output;
  std::size_t consumed = 0;
  CHECK(specfmt::decode_compact_record(row, row_size, consumed, output));
  CHECK_EQ(consumed, row_size);
  CHECK_EQ(output.global_index, 0u);
  CHECK_EQ(output.batch_id, 0u);
  CHECK_EQ(output.record_in_batch, 0u);
  CHECK_EQ(static_cast<int>(output.status), static_cast<int>(input.status));
  CHECK_EQ(output.missing_mask, input.missing_mask);
  CHECK_EQ(output.complete_fields, input.complete_fields);
  for (int i = 0; i < specfmt::kFieldCount; ++i) {
    CHECK_EQ(static_cast<int>(output.fields[i].verdict),
             static_cast<int>(input.fields[i].verdict));
    CHECK_EQ(static_cast<int>(output.fields[i].boundary),
             static_cast<int>(input.fields[i].boundary));
    CHECK_EQ(output.fields[i].category, input.fields[i].category);
    CHECK_EQ(output.fields[i].length, input.fields[i].length);
    CHECK_EQ(output.fields[i].offset, input.fields[i].offset);
  }
}

void test_size_parser() {
  std::uint64_t value = 0;
  CHECK(specfmt::parse_byte_size("4096", value));
  CHECK_EQ(value, 4096u);
  CHECK(specfmt::parse_byte_size("4KiB", value));
  CHECK_EQ(value, 4096u);
  CHECK(specfmt::parse_byte_size("2MiB", value));
  CHECK_EQ(value, 2u * 1024 * 1024);
  CHECK(!specfmt::parse_byte_size("12x", value));
  CHECK(!specfmt::parse_byte_size("", value));
}

}  // namespace

int main() {
  test_utf8_categories();
  check_randomized_utf8();
  test_serialization();
  test_size_parser();
  test_engine_boundaries_and_split();
  if (failures != 0) {
    std::cerr << "FAILED " << failures << " checks out of " << checks << '\n';
    return 1;
  }
  std::cout << "PASS " << checks << " checks\n";
  return 0;
}
