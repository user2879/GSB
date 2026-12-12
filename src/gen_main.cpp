#include "specfmt/engine.hpp"
#include "specfmt/format.hpp"
#include "specfmt/utf8.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;

class Writer {
 public:
  ~Writer() { close(); }

  bool open(const fs::path& path) {
    close();
    fd_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    buffer_.resize(4u << 20);
    used_ = 0;
    return fd_ >= 0;
  }

  bool write(const void* data, std::size_t size) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    while (size != 0) {
      if (used_ == buffer_.size()) {
        if (!flush()) return false;
      }
      const std::size_t take = std::min(size, buffer_.size() - used_);
      std::memcpy(buffer_.data() + used_, p, take);
      used_ += take;
      p += take;
      size -= take;
    }
    return true;
  }

  bool write(std::string_view text) { return write(text.data(), text.size()); }

  bool flush() {
    std::size_t offset = 0;
    while (offset < used_) {
      const ssize_t n = ::write(fd_, buffer_.data() + offset, used_ - offset);
      if (n < 0) {
        if (errno == EINTR) continue;
        return false;
      }
      offset += static_cast<std::size_t>(n);
    }
    used_ = 0;
    return true;
  }

  bool close() {
    if (fd_ < 0) return true;
    const bool ok = flush();
    const bool close_ok = ::close(fd_) == 0;
    fd_ = -1;
    return ok && close_ok;
  }

 private:
  int fd_ = -1;
  std::vector<std::uint8_t> buffer_;
  std::size_t used_ = 0;
};

struct GeneratedField {
  std::string bytes;
  specfmt::FieldResult truth;
};

struct Tier {
  int files = 2;
  std::uint64_t bytes_per_file = 64u << 10;
  std::string name;
};

std::string tsv_safe(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 4);
  for (char c : text) {
    out.push_back((c == '\t' || c == '\n' || c == '\r') ? ' ' : c);
  }
  return out;
}

bool starts_with_bom(const std::string& bytes) {
  return bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xef &&
         static_cast<unsigned char>(bytes[1]) == 0xbb &&
         static_cast<unsigned char>(bytes[2]) == 0xbf;
}

GeneratedField valid_field(std::string bytes) {
  GeneratedField field;
  field.bytes = std::move(bytes);
  field.truth.verdict = specfmt::Verdict::valid;
  field.truth.category = static_cast<std::uint8_t>(specfmt::Category::none);
  field.truth.length = static_cast<std::uint32_t>(field.bytes.size());
  field.truth.offset = 0;
  if (field.bytes.empty()) {
    field.truth.boundary = specfmt::Boundary::empty;
  } else if (field.bytes.size() == 1) {
    field.truth.boundary = specfmt::Boundary::single_byte;
  } else if (starts_with_bom(field.bytes)) {
    field.truth.boundary = specfmt::Boundary::bom_prefixed;
  } else {
    field.truth.boundary = specfmt::Boundary::normal;
  }
  return field;
}

GeneratedField invalid_field(std::string prefix, std::string invalid,
                             std::string suffix, specfmt::Category category,
                             std::uint32_t relative_offset = 0) {
  GeneratedField field;
  field.bytes = std::move(prefix);
  const std::uint32_t offset = static_cast<std::uint32_t>(field.bytes.size()) +
                               relative_offset;
  field.bytes += invalid;
  field.bytes += suffix;
  field.truth.verdict = specfmt::Verdict::invalid;
  field.truth.category = static_cast<std::uint8_t>(category);
  field.truth.length = static_cast<std::uint32_t>(field.bytes.size());
  field.truth.offset = offset;
  field.truth.boundary = starts_with_bom(field.bytes)
                             ? specfmt::Boundary::bom_prefixed
                             : specfmt::Boundary::normal;
  return field;
}

GeneratedField truncated_field(std::string prefix, std::string partial,
                               specfmt::Category category) {
  GeneratedField field;
  field.bytes = std::move(prefix);
  field.truth.offset = static_cast<std::uint32_t>(field.bytes.size());
  field.bytes += partial;
  field.truth.verdict = specfmt::Verdict::invalid;
  field.truth.category = static_cast<std::uint8_t>(category);
  field.truth.length = static_cast<std::uint32_t>(field.bytes.size());
  field.truth.boundary = starts_with_bom(field.bytes)
                             ? specfmt::Boundary::bom_prefixed
                             : specfmt::Boundary::normal;
  return field;
}

std::string chinese_phrase(std::mt19937_64& rng) {
  static const std::array<const char*, 10> phrases = {
      "云南省昆明市西山区", "四川省峨眉山市", "西藏自治区林芝市墨脱县",
      "海南省五指山市", "浙江省天目山保护区", "贵州省梵净山", "福建省武夷山",
      "甘肃省祁连山", "广西壮族自治区弄岗保护区", "吉林省长白山"};
  return phrases[static_cast<std::size_t>(rng() % phrases.size())];
}

std::string ascii_phrase(std::mt19937_64& rng) {
  static const std::array<const char*, 8> phrases = {
      "Quercus", "Rosa roxburghii", "Abies spectabilis", "Amanita muscaria",
      "Ligusticum", "Campanula", "Papilio machaon", "Citrus reticulata"};
  return phrases[static_cast<std::size_t>(rng() % phrases.size())];
}

std::string supplementary_phrase(std::mt19937_64& rng) {
  static const std::array<const char*, 6> phrases = {
      "\xf0\x9f\x8c\xbf", "\xf0\x9f\xa6\x8b", "\xf0\x9f\x8c\xb2",
      "\xf0\x9f\xa7\xac", "\xf0\x9f\x8d\x80", "\xf0\x9f\xa6\xa0"};
  return phrases[static_cast<std::size_t>(rng() % phrases.size())];
}

GeneratedField make_pattern(int pattern, specfmt::FieldId field,
                            std::mt19937_64& rng) {
  const std::string stem = chinese_phrase(rng);
  const std::string latin = ascii_phrase(rng);
  std::string field_hint;
  switch (field) {
    case specfmt::FieldId::species:
      field_hint = latin + " " + stem;
      break;
    case specfmt::FieldId::locality:
      field_hint = stem + " 海拔1200m";
      break;
    case specfmt::FieldId::notes:
      field_hint = "枝叶完整，花果并存；备注：" + stem;
      break;
    case specfmt::FieldId::collector:
      field_hint = "采集人 张伟、李娜；记录 " + latin;
      break;
  }
  switch (pattern) {
    case 0:
      return valid_field(latin + " / " + std::to_string(rng() % 1000));
    case 1:
      return valid_field(field_hint);
    case 2:
      return valid_field(field_hint + " " + supplementary_phrase(rng));
    case 3:
      return valid_field({});
    case 4:
      return valid_field(std::string(1, static_cast<char>('A' + (rng() % 26))));
    case 5: {
      std::string bom = "\xef\xbb\xbf";
      return valid_field(bom + field_hint);
    }
    case 6:
      return invalid_field(field_hint + " ", "\xc0\xaf", "尾",
                           specfmt::Category::overlong);
    case 7:
      return invalid_field(field_hint + " ", "\xed\xa0\x80", "尾",
                           specfmt::Category::surrogate);
    case 8:
      return invalid_field(field_hint + " ", "\x80", "尾",
                           specfmt::Category::orphan_continuation);
    case 9:
      return invalid_field(field_hint + " ", "\xe1\x80\x41", "尾",
                           specfmt::Category::invalid_continuation);
    case 10:
      return invalid_field(field_hint + " ", "\xfe", "尾",
                           specfmt::Category::invalid_lead);
    case 11:
      return invalid_field(field_hint + " ", "\xf4\x90\x80\x80", "尾",
                           specfmt::Category::out_of_range);
    case 12:
      return truncated_field(field_hint + " ", "\xe6\x9f",
                             specfmt::Category::truncated);
    case 13:
      return truncated_field(field_hint + " ", "\xe2\x82",
                             specfmt::Category::truncated);
    case 14:
      return truncated_field(field_hint + " ", "\xf0\x9f\x8c",
                             specfmt::Category::truncated);
    case 15:
      return invalid_field("\xef\xbb\xbf" + field_hint + " ",
                           "\xed\xbf\xbf", "尾", specfmt::Category::surrogate);
    default:
      return valid_field(field_hint);
  }
}

GeneratedField make_field(std::uint64_t record_index, specfmt::FieldId field,
                          std::mt19937_64& rng) {
  if (record_index == 0) {
    switch (field) {
      case specfmt::FieldId::species:
        return valid_field({});
      case specfmt::FieldId::locality:
        return valid_field("x");
      case specfmt::FieldId::notes:
        return valid_field(std::string("\xef\xbb\xbf") + "BOM 前置备注");
      case specfmt::FieldId::collector:
        return valid_field("张伟");
    }
  } else if (record_index == 1) {
    const int offset = static_cast<int>(field) - 1;
    return make_pattern(6 + offset, field, rng);
  } else if (record_index == 2) {
    const int patterns[4] = {11, 10, 12, 13};
    return make_pattern(patterns[static_cast<int>(field) - 1], field, rng);
  } else if (record_index == 3) {
    const int patterns[4] = {15, 2, 1, 3};
    return make_pattern(patterns[static_cast<int>(field) - 1], field, rng);
  }

  constexpr std::array<int, 16> weights = {
      0, 1, 2, 3, 4, 5, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11};
  const int pattern = weights[static_cast<std::size_t>(rng() % weights.size())];
  return make_pattern(pattern, field, rng);
}

void write_be32(std::string& out, std::uint32_t value) {
  out.push_back(static_cast<char>((value >> 24) & 0xff));
  out.push_back(static_cast<char>((value >> 16) & 0xff));
  out.push_back(static_cast<char>((value >> 8) & 0xff));
  out.push_back(static_cast<char>(value & 0xff));
}

std::string encode_frame(std::uint8_t tag, const std::string& body) {
  std::string frame;
  frame.reserve(body.size() + 5);
  write_be32(frame, static_cast<std::uint32_t>(body.size() + 5));
  frame.push_back(static_cast<char>(tag));
  frame += body;
  return frame;
}

void add_sample(specfmt::BatchStats& batch, specfmt::Category category,
                std::uint32_t record_in_batch, std::uint32_t global,
                std::uint8_t field_id, std::uint32_t offset) {
  const int index = static_cast<int>(category);
  if (index <= 0 || index >= specfmt::kCategoryCount) return;
  std::uint8_t& count = batch.sample_count[index];
  if (count >= batch.samples[index].size()) return;
  auto& sample = batch.samples[index][count++];
  sample.present = true;
  sample.record_in_batch = record_in_batch;
  sample.global_record = global;
  sample.field_id = field_id;
  sample.field_offset = offset;
}

void account_complete_field(specfmt::BatchStats& batch,
                            const specfmt::FieldResult& field,
                            std::uint32_t record_in_batch, std::uint32_t global,
                            std::uint8_t field_id) {
  ++batch.complete_fields;
  const specfmt::Boundary boundary = field.boundary;
  if (boundary == specfmt::Boundary::empty) ++batch.empty_fields;
  if (boundary == specfmt::Boundary::single_byte) ++batch.single_byte_fields;
  if (boundary == specfmt::Boundary::bom_prefixed) ++batch.bom_prefixed_fields;
  if (field.verdict == specfmt::Verdict::valid) {
    ++batch.valid_fields;
  } else {
    ++batch.invalid_fields;
    const auto category = static_cast<specfmt::Category>(field.category);
    ++batch.category_counts[static_cast<int>(category)];
    add_sample(batch, category, record_in_batch, global, field_id, field.offset);
  }
}

std::string batch_header() {
  return "batch_id\tbatch_name\tpath\tbytes\tfirst_global_record_no\trecords\t"
         "complete_records\tunfinished_records\tcomplete_fields\tvalid_fields\t"
         "invalid_fields\tempty_fields\tsingle_byte_fields\tbom_prefixed_fields\t"
         "partial_fields\tmissing_fields\ttruncated\toverlong\tsurrogate\t"
         "orphan_continuation\tinvalid_continuation\tinvalid_lead\tout_of_range\n";
}

std::string batch_table(const std::vector<specfmt::BatchStats>& batches) {
  std::ostringstream out;
  out << batch_header();
  for (const auto& batch : batches) {
    out << batch.id << '\t' << tsv_safe(batch.name) << '\t'
        << tsv_safe(batch.path) << '\t' << batch.bytes << '\t'
        << (batch.records ? batch.first_global + 1 : 0) << '\t'
        << batch.records << '\t' << batch.complete_records << '\t'
        << batch.unfinished_records << '\t' << batch.complete_fields << '\t'
        << batch.valid_fields << '\t' << batch.invalid_fields << '\t'
        << batch.empty_fields << '\t' << batch.single_byte_fields << '\t'
        << batch.bom_prefixed_fields << '\t' << batch.partial_fields << '\t'
        << batch.missing_fields;
    for (int i = 1; i < specfmt::kCategoryCount; ++i) {
      out << '\t' << batch.category_counts[i];
    }
    out << '\n';
  }
  return out.str();
}

std::string category_table(const std::vector<specfmt::BatchStats>& batches) {
  std::ostringstream out;
  out << "batch_id\tbatch_name\tcategory\tcategory_zh\tcount";
  for (int i = 1; i <= 3; ++i) {
    out << "\tsample" << i << "_record_no\tsample" << i
        << "_field_id\tsample" << i << "_field_name\tsample" << i
        << "_field_offset";
  }
  out << '\n';
  for (const auto& batch : batches) {
    for (int category = 1; category < specfmt::kCategoryCount; ++category) {
      out << batch.id << '\t' << tsv_safe(batch.name) << '\t'
          << specfmt::category_name(static_cast<specfmt::Category>(category))
          << '\t'
          << specfmt::category_name_zh(static_cast<specfmt::Category>(category))
          << '\t' << batch.category_counts[category];
      for (int s = 0; s < 3; ++s) {
        if (s < batch.sample_count[category]) {
          const auto& sample = batch.samples[category][s];
          out << '\t' << (sample.record_in_batch + 1) << '\t'
              << static_cast<unsigned>(sample.field_id) << '\t'
              << specfmt::field_id_name(sample.field_id) << '\t'
              << sample.field_offset;
        } else {
          out << "\t0\t0\t\t0";
        }
      }
      out << '\n';
    }
  }
  return out.str();
}

std::string expected_summary(const std::vector<specfmt::BatchStats>& batches,
                             std::uint64_t total_bytes, std::uint64_t records) {
  std::uint64_t invalid = 0;
  std::uint64_t complete_fields = 0;
  std::uint64_t valid = 0;
  std::uint64_t complete = 0;
  std::uint64_t unfinished = 0;
  std::uint64_t empty = 0;
  std::uint64_t single = 0;
  std::uint64_t bom = 0;
  std::uint64_t partial = 0;
  std::uint64_t missing = 0;
  std::array<std::uint64_t, specfmt::kCategoryCount> categories{};
  for (const auto& batch : batches) {
    invalid += batch.invalid_fields;
    complete_fields += batch.complete_fields;
    valid += batch.valid_fields;
    complete += batch.complete_records;
    unfinished += batch.unfinished_records;
    empty += batch.empty_fields;
    single += batch.single_byte_fields;
    bom += batch.bom_prefixed_fields;
    partial += batch.partial_fields;
    missing += batch.missing_fields;
    for (int i = 0; i < specfmt::kCategoryCount; ++i) {
      categories[i] += batch.category_counts[i];
    }
  }
  std::ostringstream out;
  out << "{\n  \"status\": \"ok\",\n  \"generator\": true,\n"
      << "  \"batches\": " << batches.size() << ",\n"
      << "  \"input_bytes\": " << total_bytes << ",\n"
      << "  \"records\": " << records << ",\n"
      << "  \"complete_records\": " << complete << ",\n"
      << "  \"unfinished_records\": " << unfinished << ",\n"
      << "  \"complete_fields\": " << complete_fields << ",\n"
      << "  \"valid_fields\": " << valid << ",\n"
      << "  \"invalid_fields\": " << invalid << ",\n"
      << "  \"empty_fields\": " << empty << ",\n"
      << "  \"single_byte_fields\": " << single << ",\n"
      << "  \"bom_prefixed_fields\": " << bom << ",\n"
      << "  \"partial_fields\": " << partial << ",\n"
      << "  \"missing_fields\": " << missing << ",\n"
      << "  \"category_counts\": {";
  for (int i = 1; i < specfmt::kCategoryCount; ++i) {
    if (i != 1) out << ", ";
    out << '"' << specfmt::category_name(static_cast<specfmt::Category>(i))
        << "\": " << categories[i];
  }
  std::uint64_t sum = 0;
  for (int i = 1; i < specfmt::kCategoryCount; ++i) sum += categories[i];
  out << "},\n  \"category_sum_matches_invalid_fields\": "
      << (sum == invalid ? "true" : "false") << "\n}\n";
  return out.str();
}

bool write_text(const fs::path& path, const std::string& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  return static_cast<bool>(out);
}

bool parse_u64(const std::string& text, std::uint64_t& value) {
  try {
    std::size_t used = 0;
    value = std::stoull(text, &used);
    return used == text.size();
  } catch (const std::exception&) {
    return false;
  }
}

void usage() {
  std::cout
      << "specfmt_gen --out DIR [--tier tiny|functional|medium|large|latency]\n"
      << "            [--files N] [--mib-per-file M] [--seed N]\n"
      << "            [--truncate none|partial_field|missing_fields|partial_header]\n"
      << "            [--no-cases]\n\n"
      << "Tiers: tiny=2x64KiB, functional=4x256KiB, medium=16x16MiB,\n"
      << "       large=8x80MiB (640MiB), latency=1x128MiB.\n";
}

}  // namespace

int main(int argc, char** argv) {
  std::ios::sync_with_stdio(false);
  std::string out_dir;
  std::string tier_name = "functional";
  std::uint64_t files_override = 0;
  std::uint64_t mib_override = 0;
  std::uint64_t seed = 0x5eed1234ull;
  std::string truncate_mode = "partial_field";
  bool write_cases = true;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto need = [&](std::string& target) -> bool {
      if (i + 1 >= argc) return false;
      target = argv[++i];
      return true;
    };
    std::string value;
    if (arg == "--out" || arg == "-o") {
      if (!need(out_dir)) {
        std::cerr << "specfmt_gen: --out requires a value\n";
        return 2;
      }
    } else if (arg.rfind("--out=", 0) == 0) {
      out_dir = arg.substr(6);
    } else if (arg == "--tier") {
      if (!need(tier_name)) return 2;
    } else if (arg == "--files") {
      if (!need(value) || !parse_u64(value, files_override) || files_override == 0) {
        std::cerr << "specfmt_gen: invalid --files\n";
        return 2;
      }
    } else if (arg == "--mib-per-file") {
      if (!need(value) || !parse_u64(value, mib_override) || mib_override == 0) {
        std::cerr << "specfmt_gen: invalid --mib-per-file\n";
        return 2;
      }
    } else if (arg == "--seed") {
      if (!need(value) || !parse_u64(value, seed)) {
        std::cerr << "specfmt_gen: invalid --seed\n";
        return 2;
      }
    } else if (arg == "--truncate") {
      if (!need(truncate_mode)) return 2;
    } else if (arg == "--no-cases") {
      write_cases = false;
    } else if (arg == "--help" || arg == "-h") {
      usage();
      return 0;
    } else {
      std::cerr << "specfmt_gen: unknown option " << arg << '\n';
      return 2;
    }
  }
  if (out_dir.empty()) {
    usage();
    return 2;
  }

  Tier tier;
  if (tier_name == "tiny") {
    tier = {2, 64u << 10, tier_name};
  } else if (tier_name == "functional") {
    tier = {4, 256u << 10, tier_name};
  } else if (tier_name == "medium") {
    tier = {16, 16ull << 20, tier_name};
  } else if (tier_name == "large") {
    tier = {8, 80ull << 20, tier_name};
  } else if (tier_name == "latency") {
    tier = {1, 128ull << 20, tier_name};
  } else {
    std::cerr << "specfmt_gen: unknown tier " << tier_name << '\n';
    return 2;
  }
  if (files_override != 0) tier.files = static_cast<int>(files_override);
  if (mib_override != 0) tier.bytes_per_file = mib_override << 20;
  if (tier.files <= 0) {
    std::cerr << "specfmt_gen: files must be positive\n";
    return 2;
  }
  if (truncate_mode != "none" && truncate_mode != "partial_field" &&
      truncate_mode != "missing_fields" &&
      truncate_mode != "partial_header") {
    std::cerr << "specfmt_gen: invalid --truncate\n";
    return 2;
  }

  std::error_code ec;
  const fs::path out(out_dir);
  fs::remove_all(out, ec);
  fs::create_directories(out / "batches", ec);
  fs::create_directories(out / "expected", ec);
  if (ec) {
    std::cerr << "specfmt_gen: cannot create output directory: " << ec.message()
              << '\n';
    return 2;
  }

  const bool cases_enabled =
      write_cases && static_cast<std::uint64_t>(tier.files) * tier.bytes_per_file <=
                          (4ull << 20);
  Writer cases;
  if (cases_enabled) {
    if (!cases.open(out / "expected" / "cases.tsv")) return 2;
    cases.write(
        "global_record_no\trecord_no\trecord_status\tfield_id\tfield_name\t"
        "verdict\tboundary\tcategory\tfirst_invalid_offset\tlength\n");
  }

  Writer expected;
  if (!expected.open(out / "expected" / "records.bin")) {
    std::cerr << "specfmt_gen: cannot create expected/records.bin\n";
    return 2;
  }
  std::array<std::uint8_t, specfmt::kResultHeaderSize> header{};
  if (!expected.write(header.data(), header.size())) return 2;

  std::mt19937_64 rng(seed);
  std::vector<specfmt::BatchStats> batches;
  std::uint64_t global_records = 0;
  std::uint64_t total_bytes = 0;
  const auto begin = std::chrono::steady_clock::now();

  for (int file_index = 0; file_index < tier.files; ++file_index) {
    specfmt::BatchStats batch;
    batch.id = static_cast<std::uint32_t>(file_index);
    std::ostringstream name;
    name << "batch-" << std::setw(3) << std::setfill('0') << file_index << ".spf";
    batch.name = name.str();
    const fs::path batch_path = out / "batches" / batch.name;
    batch.path = batch_path.string();
    Writer raw;
    if (!raw.open(batch_path)) {
      std::cerr << "specfmt_gen: cannot create " << batch_path << '\n';
      return 2;
    }

    std::uint64_t file_bytes = 0;
    std::uint64_t record_index = 0;
    while (file_bytes < tier.bytes_per_file) {
      std::array<GeneratedField, specfmt::kFieldCount> fields;
      std::string frame_bytes;
      frame_bytes.reserve(512);
      specfmt::RecordResult truth;
      truth.global_index = static_cast<std::uint32_t>(global_records);
      truth.batch_id = batch.id;
      truth.record_in_batch = static_cast<std::uint32_t>(batch.records);
      truth.status = specfmt::RecordStatus::complete;
      truth.missing_mask = 0;
      truth.complete_fields = 4;
      for (int f = 0; f < specfmt::kFieldCount; ++f) {
        const auto field_id = static_cast<specfmt::FieldId>(f + 1);
        fields[f] = make_field(record_index, field_id, rng);
        const std::string frame = encode_frame(static_cast<std::uint8_t>(field_id),
                                               fields[f].bytes);
        frame_bytes += frame;
        truth.fields[f] = fields[f].truth;
      }
      if (!raw.write(frame_bytes)) return 2;
      file_bytes += frame_bytes.size();
      if (batch.records == 0) batch.first_global = global_records;
      for (int f = 0; f < specfmt::kFieldCount; ++f) {
        account_complete_field(batch, fields[f].truth,
                               static_cast<std::uint32_t>(batch.records),
                               static_cast<std::uint32_t>(global_records),
                               static_cast<std::uint8_t>(f + 1));
      }
      ++batch.records;
      ++batch.complete_records;
      std::uint8_t row[specfmt::kCompactRecordMaxBytes];
      const std::size_t row_size = specfmt::encode_compact_record(truth, row);
      if (!expected.write(row, row_size)) return 2;
      if (cases_enabled) {
        for (int f = 0; f < specfmt::kFieldCount; ++f) {
          std::ostringstream line;
          line << (global_records + 1) << '\t' << batch.records << '\t'
               << "complete\t" << (f + 1) << '\t'
               << specfmt::field_id_name(static_cast<std::uint8_t>(f + 1))
               << '\t' << specfmt::verdict_name(fields[f].truth.verdict) << '\t'
               << specfmt::boundary_name(fields[f].truth.boundary) << '\t'
               << specfmt::category_name(
                      static_cast<specfmt::Category>(fields[f].truth.category))
               << '\t' << fields[f].truth.offset << '\t'
               << fields[f].truth.length << '\n';
          if (!cases.write(line.str())) return 2;
        }
      }
      ++global_records;
      ++record_index;
    }

    if (file_index == tier.files - 1 && truncate_mode != "none") {
      specfmt::RecordResult truth;
      truth.global_index = static_cast<std::uint32_t>(global_records);
      truth.batch_id = batch.id;
      truth.record_in_batch = static_cast<std::uint32_t>(batch.records);
      truth.status = specfmt::RecordStatus::unfinished_tail;
      truth.missing_mask = 0x0f;
      truth.complete_fields = 0;
      for (int f = 0; f < specfmt::kFieldCount; ++f) {
        truth.fields[f].verdict = specfmt::Verdict::unfinished;
        truth.fields[f].boundary = specfmt::Boundary::missing;
      }
      if (truncate_mode == "partial_header") {
        const std::string partial = std::string("\x00\x00", 2);
        if (!raw.write(partial)) return 2;
        file_bytes += partial.size();
      } else if (truncate_mode == "missing_fields") {
        for (int f = 0; f < 2; ++f) {
          GeneratedField field = make_field(4, static_cast<specfmt::FieldId>(f + 1), rng);
          const std::string frame =
              encode_frame(static_cast<std::uint8_t>(f + 1), field.bytes);
          if (!raw.write(frame)) return 2;
          file_bytes += frame.size();
          truth.fields[f] = field.truth;
          ++truth.complete_fields;
          truth.missing_mask &= static_cast<std::uint8_t>(~(1u << f));
          account_complete_field(batch, field.truth,
                                 static_cast<std::uint32_t>(batch.records),
                                 static_cast<std::uint32_t>(global_records),
                                 static_cast<std::uint8_t>(f + 1));
        }
        batch.missing_fields += 2;
      } else {
        for (int f = 0; f < 3; ++f) {
          GeneratedField field = make_field(4, static_cast<specfmt::FieldId>(f + 1), rng);
          const std::string frame =
              encode_frame(static_cast<std::uint8_t>(f + 1), field.bytes);
          if (!raw.write(frame)) return 2;
          file_bytes += frame.size();
          truth.fields[f] = field.truth;
          ++truth.complete_fields;
          truth.missing_mask &= static_cast<std::uint8_t>(~(1u << f));
          account_complete_field(batch, field.truth,
                                 static_cast<std::uint32_t>(batch.records),
                                 static_cast<std::uint32_t>(global_records),
                                 static_cast<std::uint8_t>(f + 1));
        }
        GeneratedField partial =
            valid_field("未完成采集人：" + chinese_phrase(rng));
        const std::uint32_t declared = 5 + static_cast<std::uint32_t>(partial.bytes.size());
        std::string prefix;
        write_be32(prefix, declared);
        prefix.push_back(4);
        const std::size_t keep = std::min<std::size_t>(4, partial.bytes.size());
        prefix.append(partial.bytes.data(), keep);
        if (!raw.write(prefix)) return 2;
        file_bytes += prefix.size();
        truth.fields[3].verdict = specfmt::Verdict::unfinished;
        truth.fields[3].boundary = specfmt::Boundary::partial;
        truth.fields[3].length = static_cast<std::uint32_t>(keep);
        ++batch.partial_fields;
      }
      if (truncate_mode == "partial_header") {
        batch.missing_fields += 4;
      }
      if (batch.records == 0) batch.first_global = global_records;
      ++batch.records;
      ++batch.unfinished_records;
      std::uint8_t row[specfmt::kCompactRecordMaxBytes];
      const std::size_t row_size = specfmt::encode_compact_record(truth, row);
      if (!expected.write(row, row_size)) return 2;
      if (cases_enabled) {
        for (int f = 0; f < specfmt::kFieldCount; ++f) {
          std::ostringstream line;
          line << (global_records + 1) << '\t' << batch.records
               << "\tunfinished_tail\t" << (f + 1) << '\t'
               << specfmt::field_id_name(static_cast<std::uint8_t>(f + 1))
               << '\t' << specfmt::verdict_name(truth.fields[f].verdict) << '\t'
               << specfmt::boundary_name(truth.fields[f].boundary) << '\t'
               << specfmt::category_name(
                      static_cast<specfmt::Category>(truth.fields[f].category))
               << '\t' << truth.fields[f].offset << '\t'
               << truth.fields[f].length << '\n';
          if (!cases.write(line.str())) return 2;
        }
      }
      ++global_records;
    }

    if (!raw.close()) {
      std::cerr << "specfmt_gen: failed writing " << batch_path << '\n';
      return 2;
    }
    batch.bytes = file_bytes;
    total_bytes += file_bytes;
    batches.push_back(std::move(batch));
  }
  if (!expected.flush()) return 2;
  specfmt::encode_result_header(header.data(), global_records,
                                static_cast<std::uint32_t>(batches.size()));
  // Reopen for the small header write so the buffered expected row stream can be
  // closed cleanly first.
  if (!expected.close()) return 2;
  const int expected_fd =
      ::open((out / "expected" / "records.bin").c_str(), O_RDWR | O_CLOEXEC);
  if (expected_fd < 0) return 2;
  ssize_t wrote = 0;
  do {
    wrote = ::pwrite(expected_fd, header.data(), header.size(), 0);
  } while (wrote < 0 && errno == EINTR);
  ::close(expected_fd);
  if (wrote != static_cast<ssize_t>(header.size())) return 2;
  if (cases_enabled && !cases.close()) return 2;

  if (!write_text(out / "expected" / "batches.tsv", batch_table(batches)) ||
      !write_text(out / "expected" / "category_counts.tsv",
                  category_table(batches)) ||
      !write_text(out / "expected" / "summary.json",
                  expected_summary(batches, total_bytes, global_records))) {
    std::cerr << "specfmt_gen: failed writing expected tables\n";
    return 2;
  }
  std::ostringstream manifest;
  manifest << "batch_id\tbatch_name\tpath\tbytes\trecords\n";
  for (const auto& batch : batches) {
    manifest << batch.id << '\t' << batch.name << '\t' << batch.path << '\t'
             << batch.bytes << '\t' << batch.records << '\n';
  }
  manifest << "# tier=" << tier.name << " seed=" << seed
           << " truncate=" << truncate_mode << " expected_records="
           << global_records << '\n';
  if (!write_text(out / "manifest.tsv", manifest.str())) return 2;

  const auto finish = std::chrono::steady_clock::now();
  const double seconds = std::chrono::duration<double>(finish - begin).count();
  std::cout << std::fixed << std::setprecision(3)
            << "SPFMT_GEN ok tier=" << tier.name << " files=" << batches.size()
            << " bytes=" << total_bytes << " mib="
            << (static_cast<double>(total_bytes) / (1024.0 * 1024.0))
            << " records=" << global_records << " seconds=" << seconds
            << " expected=" << (out / "expected" / "records.bin").string()
            << '\n';
  return 0;
}
