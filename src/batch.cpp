#include "foldrecode/batch.hpp"

#include "foldrecode/json.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace foldrecode {
namespace {

constexpr char kBinaryMagic[8] = {'F', 'O', 'L', 'D', 'B', 'A', 'T', '1'};
constexpr uint32_t kBinaryVersion = 1;
constexpr size_t kColumnHeaderBytes = 48;
constexpr uint32_t kMaxArrayEntries = 16u * 1024u * 1024u;

uint64_t file_size(const std::string& path, bool* ok) {
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    *ok = false;
    return 0;
  }
  *ok = true;
  return static_cast<uint64_t>(st.st_size);
}

bool read_at(const std::string& path, uint64_t offset, void* dst, size_t n,
             std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error) *error = "cannot open " + path;
    return false;
  }
  in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
  if (!in) {
    if (error) *error = "cannot seek in " + path;
    return false;
  }
  in.read(static_cast<char*>(dst), static_cast<std::streamsize>(n));
  if (static_cast<size_t>(in.gcount()) != n) {
    if (error) *error = "short read in " + path;
    return false;
  }
  return true;
}

uint32_t rd32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}
uint64_t rd64(const uint8_t* p) {
  uint64_t v;
  std::memcpy(&v, p, 8);
  return v;
}

std::string parent_dir(const std::string& path) {
  size_t p = path.find_last_of('/');
  if (p == std::string::npos) return ".";
  if (p == 0) return "/";
  return path.substr(0, p);
}

std::string join_path(const std::string& base, const std::string& rel) {
  if (rel.empty()) return rel;
  if (rel[0] == '/') return rel;
  if (base.empty() || base == ".") return rel;
  if (base.back() == '/') return base + rel;
  return base + "/" + rel;
}

bool parse_u32(const JsonValue& v, uint32_t* out) {
  if (!v.is_number()) return false;
  long long x = v.as_int(-1);
  if (x < 0 || x > static_cast<long long>(std::numeric_limits<uint32_t>::max())) {
    if (v.is_double()) return false;
  }
  double d = v.as_double();
  if (d < 0 || d > static_cast<double>(std::numeric_limits<uint32_t>::max())) {
    return false;
  }
  *out = static_cast<uint32_t>(d);
  return true;
}

bool parse_u64(const JsonValue& v, uint64_t* out) {
  if (!v.is_number()) return false;
  double d = v.as_double(-1);
  if (d < 0 || d > static_cast<double>(std::numeric_limits<uint64_t>::max())) {
    return false;
  }
  *out = static_cast<uint64_t>(d);
  return true;
}

std::string id_from_json(const JsonValue& v, uint32_t index) {
  if (v.is_string()) return v.as_string();
  if (v.is_number()) return std::to_string(v.as_int());
  return std::to_string(index);
}

bool parse_mapping(const JsonValue& v, std::vector<MapEntry>* out,
                   std::string* error) {
  out->clear();
  if (v.is_array()) {
    const auto& a = v.as_array();
    // A flat [old0,new0,old1,new1,...] form avoids one heap allocation per
    // entry and is useful for large historical mapping tables.
    if (!a.empty() && a.front().is_number()) {
      if ((a.size() & 1u) != 0) {
        *error = "flat mapping must contain an even number of integers";
        return false;
      }
      out->reserve(a.size() / 2);
      for (size_t i = 0; i < a.size(); i += 2) {
        MapEntry me;
        if (!parse_u32(a[i], &me.old_code) || !parse_u32(a[i + 1], &me.new_code)) {
          *error = "flat mapping has a non-32-bit integer at entry " +
                   std::to_string(i / 2);
          return false;
        }
        out->push_back(me);
      }
      return true;
    }
    for (size_t i = 0; i < a.size(); ++i) {
      const auto& e = a[i];
      MapEntry me;
      if (e.is_array()) {
        const auto& pair = e.as_array();
        if (pair.size() != 2 || !parse_u32(pair[0], &me.old_code) ||
            !parse_u32(pair[1], &me.new_code)) {
          *error = "mapping entry " + std::to_string(i) + " is not [old,new]";
          return false;
        }
      } else if (e.is_object()) {
        const JsonValue* oldv = e.find("old");
        if (!oldv) oldv = e.find("old_code");
        if (!oldv) oldv = e.find("from");
        const JsonValue* newv = e.find("new");
        if (!newv) newv = e.find("new_code");
        if (!newv) newv = e.find("to");
        if (!oldv || !newv || !parse_u32(*oldv, &me.old_code) ||
            !parse_u32(*newv, &me.new_code)) {
          *error = "mapping entry " + std::to_string(i) +
                   " needs old/new fields";
          return false;
        }
      } else {
        *error = "mapping entry " + std::to_string(i) + " is not an object";
        return false;
      }
      out->push_back(me);
    }
    return true;
  }
  if (v.is_object()) {
    const JsonValue* targets = v.find("targets");
    if (targets != nullptr) {
      if (!targets->is_array()) {
        *error = "mapping targets must be an array";
        return false;
      }
      uint32_t base = 0;
      const JsonValue* basev = v.find("base");
      if (basev == nullptr) basev = v.find("first");
      if (basev == nullptr) basev = v.find("start");
      if (basev != nullptr && !parse_u32(*basev, &base)) {
        *error = "mapping base is not a 32-bit code";
        return false;
      }
      const auto& a = targets->as_array();
      if (a.size() > kMaxArrayEntries) {
        *error = "mapping targets exceed the supported entry count";
        return false;
      }
      out->reserve(a.size());
      for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].is_null()) continue;
        MapEntry me;
        if (!parse_u32(a[i], &me.new_code) ||
            static_cast<uint64_t>(base) + i >
                std::numeric_limits<uint32_t>::max()) {
          *error = "mapping targets has an invalid target at index " +
                   std::to_string(i);
          return false;
        }
        me.old_code = base + static_cast<uint32_t>(i);
        out->push_back(me);
      }
      return true;
    }
    for (const auto& kv : v.as_object()) {
      MapEntry me;
      char* end = nullptr;
      errno = 0;
      unsigned long long oldv = std::strtoull(kv.first.c_str(), &end, 10);
      if (errno != 0 || !end || *end != '\0' ||
          oldv > std::numeric_limits<uint32_t>::max()) {
        *error = "mapping object key is not a 32-bit code: " + kv.first;
        return false;
      }
      me.old_code = static_cast<uint32_t>(oldv);
      if (!parse_u32(kv.second, &me.new_code)) {
        *error = "mapping object value is not a 32-bit code for key " + kv.first;
        return false;
      }
      out->push_back(me);
    }
    return true;
  }
  *error = "mapping must be an array or object";
  return false;
}

bool parse_dictionary(const JsonValue& v, std::vector<uint32_t>* out,
                      std::string* error) {
  out->clear();
  if (v.is_array()) {
    const auto& a = v.as_array();
    if (a.size() > kMaxArrayEntries) {
      *error = "dictionary exceeds the supported entry count";
      return false;
    }
    out->reserve(a.size());
    for (const auto& value : a) {
      uint32_t code = 0;
      if (!parse_u32(value, &code)) {
        *error = "dictionary has a non-integer entry";
        return false;
      }
      out->push_back(code);
    }
    return true;
  }
  if (v.is_object()) {
    uint32_t first = 0;
    uint64_t count = 0;
    const JsonValue* firstv = v.find("first");
    if (firstv == nullptr) firstv = v.find("base");
    if (firstv == nullptr) firstv = v.find("start");
    const JsonValue* countv = v.find("count");
    if (countv == nullptr) countv = v.find("length");
    if (firstv == nullptr || countv == nullptr ||
        !parse_u32(*firstv, &first) || !parse_u64(*countv, &count) ||
        count > kMaxArrayEntries ||
        (count != 0 && static_cast<uint64_t>(first) + count - 1 >
                           std::numeric_limits<uint32_t>::max())) {
      *error = "dictionary range needs valid first and count fields";
      return false;
    }
    out->reserve(static_cast<size_t>(count));
    for (uint64_t i = 0; i < count; ++i) {
      out->push_back(first + static_cast<uint32_t>(i));
    }
    return true;
  }
  *error = "dictionary must be an array or range object";
  return false;
}

bool load_binary(const std::string& path, BatchSpec* out, std::string* error) {
  bool ok = false;
  uint64_t size = file_size(path, &ok);
  if (!ok) {
    *error = "input path is not a regular file: " + path;
    return false;
  }
  uint8_t header[32];
  if (size < sizeof(header)) {
    *error = "binary batch file is shorter than its global header";
    return false;
  }
  if (!read_at(path, 0, header, sizeof(header), error)) return false;
  if (std::memcmp(header, kBinaryMagic, 8) != 0) {
    *error = "unknown binary magic";
    return false;
  }
  uint32_t version = rd32(header + 8);
  uint32_t columns = rd32(header + 12);
  if (version != kBinaryVersion) {
    *error = "unsupported binary batch version " + std::to_string(version);
    return false;
  }
  if (columns > 4096) {
    *error = "implausible column count " + std::to_string(columns);
    return false;
  }
  out->source_path = path;
  out->base_dir = parent_dir(path);
  out->columns.clear();
  out->columns.reserve(columns);

  uint64_t offset = sizeof(header);
  for (uint32_t ci = 0; ci < columns; ++ci) {
    ColumnSpec col;
    col.column_index = ci;
    col.payload_path = path;
    col.payload_offset = offset;
    if (offset + kColumnHeaderBytes > size) {
      col.id = std::to_string(ci);
      col.header_mismatch = true;
      col.header_error_code = kColumnMismatch;
      col.header_message = "column header runs past end of file";
      out->columns.push_back(std::move(col));
      break;
    }
    uint8_t ch[kColumnHeaderBytes];
    if (!read_at(path, offset, ch, sizeof(ch), error)) return false;
    offset += kColumnHeaderBytes;
    col.id = std::to_string(rd32(ch + 0));
    col.width = rd32(ch + 4);
    col.out_width = rd32(ch + 8);
    col.length = rd64(ch + 16);
    uint64_t declared_payload = rd64(ch + 24);
    uint32_t dict_count = rd32(ch + 32);
    uint32_t map_count = rd32(ch + 36);
    col.payload_bytes = declared_payload;

    auto mark = [&](const std::string& msg) {
      col.header_mismatch = true;
      col.header_error_code = kColumnMismatch;
      col.header_message = msg;
    };
    if (!valid_width(col.width)) {
      mark("invalid code width " + std::to_string(col.width));
    }
    if (col.out_width != 0 && !valid_width(col.out_width)) {
      mark("invalid output width " + std::to_string(col.out_width));
    }
    if (col.length == 0) {
      mark("column length is zero");
    }
    if (dict_count > kMaxArrayEntries || map_count > kMaxArrayEntries) {
      mark("dictionary or mapping entry count is implausibly large");
      out->columns.push_back(std::move(col));
      break;
    }
    uint64_t arrays_offset = offset;
    uint64_t dict_bytes = static_cast<uint64_t>(dict_count) * 4;
    uint64_t map_bytes = static_cast<uint64_t>(map_count) * 8;
    if (arrays_offset + dict_bytes + map_bytes > size) {
      mark("dictionary or mapping arrays run past end of file");
      out->columns.push_back(std::move(col));
      break;
    }
    if (dict_count) {
      std::vector<uint8_t> raw(dict_bytes);
      if (!read_at(path, arrays_offset, raw.data(), raw.size(), error)) return false;
      col.dictionary.resize(dict_count);
      for (uint32_t i = 0; i < dict_count; ++i) {
        col.dictionary[i] = rd32(raw.data() + static_cast<size_t>(i) * 4);
      }
    }
    arrays_offset += dict_bytes;
    if (map_count) {
      std::vector<uint8_t> raw(map_bytes);
      if (!read_at(path, arrays_offset, raw.data(), raw.size(), error)) return false;
      col.mapping.resize(map_count);
      for (uint32_t i = 0; i < map_count; ++i) {
        col.mapping[i].old_code = rd32(raw.data() + static_cast<size_t>(i) * 8);
        col.mapping[i].new_code =
            rd32(raw.data() + static_cast<size_t>(i) * 8 + 4);
      }
    }
    offset = arrays_offset + map_bytes;
    col.payload_offset = offset;
    if (valid_width(col.width) && col.length != 0) {
      uint64_t expected = col.length * col.width;
      if (declared_payload != expected) {
        mark("payload_bytes " + std::to_string(declared_payload) +
             " does not equal length*width " + std::to_string(expected));
      }
    }
    if (offset + declared_payload > size) {
      mark("payload is truncated: declared " + std::to_string(declared_payload) +
           " bytes at offset " + std::to_string(offset) +
           " exceeds file size " + std::to_string(size));
    }
    offset += declared_payload;
    out->columns.push_back(std::move(col));
  }

  if (!out->columns.empty() && offset < size) {
    ColumnSpec& last = out->columns.back();
    if (!last.header_mismatch) {
      last.header_mismatch = true;
      last.header_error_code = kColumnMismatch;
      last.header_message = "trailing bytes after declared columns: " +
                            std::to_string(size - offset);
    }
  } else if (out->columns.empty() && size != sizeof(header)) {
    *error = "binary file declares zero columns but has trailing data";
    return false;
  }
  return true;
}

bool load_manifest(const std::string& path, BatchSpec* out, std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *error = "cannot open manifest " + path;
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  std::string text = ss.str();
  JsonValue root;
  std::string parse_error;
  if (!JsonValue::parse(text, &root, &parse_error)) {
    *error = "manifest JSON parse error: " + parse_error;
    return false;
  }
  const JsonValue* columns = root.find("columns");
  if (!columns || !columns->is_array()) {
    *error = "manifest must contain a columns array";
    return false;
  }
  out->source_path = path;
  out->base_dir = parent_dir(path);
  out->columns.clear();
  const auto& arr = columns->as_array();
  for (size_t i = 0; i < arr.size(); ++i) {
    const JsonValue& c = arr[i];
    if (!c.is_object()) {
      *error = "columns[" + std::to_string(i) + "] is not an object";
      return false;
    }
    ColumnSpec col;
    col.column_index = static_cast<uint32_t>(i);
    const JsonValue* id = c.find("id");
    col.id = id ? id_from_json(*id, static_cast<uint32_t>(i))
                : std::to_string(i);
    const JsonValue* length = c.find("length");
    const JsonValue* width = c.find("width");
    if (!length || !parse_u64(*length, &col.length)) {
      col.header_mismatch = true;
      col.header_error_code = kColumnMismatch;
      col.header_message = "missing or invalid length";
    }
    if (!width || !parse_u32(*width, &col.width)) {
      col.header_mismatch = true;
      col.header_error_code = kColumnMismatch;
      col.header_message += (col.header_message.empty() ? "" : "; ") +
                            std::string("missing or invalid width");
    }
    const JsonValue* ow = c.find("out_width");
    if (ow && !parse_u32(*ow, &col.out_width)) {
      col.header_mismatch = true;
      col.header_error_code = kColumnMismatch;
      col.header_message += (col.header_message.empty() ? "" : "; ") +
                            std::string("invalid out_width");
    }
    const JsonValue* dict = c.find("dictionary");
    if (dict) {
      std::string dict_error;
      if (!parse_dictionary(*dict, &col.dictionary, &dict_error)) {
        col.header_mismatch = true;
        col.header_error_code = kColumnMismatch;
        col.header_message += (col.header_message.empty() ? "" : "; ") +
                              dict_error;
      }
    } else {
      col.header_mismatch = true;
      col.header_error_code = kColumnMismatch;
      col.header_message += (col.header_message.empty() ? "" : "; ") +
                            std::string("missing dictionary");
    }
    const JsonValue* mapping = c.find("mapping");
    const JsonValue* map = mapping ? mapping : c.find("map");
    if (map) {
      std::string map_error;
      if (!parse_mapping(*map, &col.mapping, &map_error)) {
        col.header_mismatch = true;
        col.header_error_code = kColumnMismatch;
        col.header_message += (col.header_message.empty() ? "" : "; ") + map_error;
      }
    } else {
      col.header_mismatch = true;
      col.header_error_code = kColumnMismatch;
      col.header_message += (col.header_message.empty() ? "" : "; ") +
                            std::string("missing mapping");
    }

    const JsonValue* data = c.find("data");
    if (!data) data = c.find("data_file");
    if (!data) data = c.find("payload");
    if (!data || !data->is_string()) {
      col.header_mismatch = true;
      col.header_error_code = kColumnMismatch;
      col.header_message += (col.header_message.empty() ? "" : "; ") +
                            std::string("missing data file path");
    } else {
      col.payload_path = join_path(out->base_dir, data->as_string());
    }
    const JsonValue* off = c.find("data_offset");
    if (off && !parse_u64(*off, &col.payload_offset)) {
      col.header_mismatch = true;
      col.header_error_code = kColumnMismatch;
      col.header_message += (col.header_message.empty() ? "" : "; ") +
                            std::string("invalid data_offset");
    }
    const JsonValue* bytes = c.find("data_bytes");
    if (bytes) {
      if (!parse_u64(*bytes, &col.payload_bytes)) {
        col.header_mismatch = true;
        col.header_error_code = kColumnMismatch;
        col.header_message += (col.header_message.empty() ? "" : "; ") +
                              std::string("invalid data_bytes");
      }
    } else if (!col.header_mismatch) {
      col.payload_bytes = col.expected_payload_bytes();
    }

    const JsonValue* ref = c.find("reference");
    if (!ref) ref = c.find("expected");
    if (ref && ref->is_string()) {
      col.reference_path = join_path(out->base_dir, ref->as_string());
    }
    const JsonValue* ref_off = c.find("reference_offset");
    if (ref_off) parse_u64(*ref_off, &col.reference_offset);
    const JsonValue* ref_bytes = c.find("reference_bytes");
    if (ref_bytes) parse_u64(*ref_bytes, &col.reference_bytes);

    if (!col.payload_path.empty()) {
      bool ok = false;
      uint64_t size = file_size(col.payload_path, &ok);
      if (!ok) {
        col.header_mismatch = true;
        col.header_error_code = kColumnMismatch;
        col.header_message += (col.header_message.empty() ? "" : "; ") +
                              std::string("data file is missing: ") +
                              col.payload_path;
      } else if (!col.header_mismatch) {
        uint64_t expected = col.expected_payload_bytes();
        if (col.payload_bytes != expected) {
          col.header_mismatch = true;
          col.header_error_code = kColumnMismatch;
          col.header_message = "data_bytes " + std::to_string(col.payload_bytes) +
                               " does not equal length*width " +
                               std::to_string(expected);
        }
        if (col.payload_offset + col.payload_bytes > size) {
          col.header_mismatch = true;
          col.header_error_code = kColumnMismatch;
          col.header_message += (col.header_message.empty() ? "" : "; ") +
                                std::string("data file is shorter than declared payload");
        }
      }
    }
    out->columns.push_back(std::move(col));
  }
  return true;
}

}  // namespace

bool load_batch(const std::string& path, BatchSpec* out, std::string* error) {
  if (!out) {
    if (error) *error = "null batch output";
    return false;
  }
  bool ok = false;
  uint64_t size = file_size(path, &ok);
  if (!ok) {
    if (error) *error = "input path is not a regular file: " + path;
    return false;
  }
  uint8_t magic[8] = {0};
  if (size >= 8) {
    std::string read_error;
    if (!read_at(path, 0, magic, sizeof(magic), &read_error)) {
      if (error) *error = read_error;
      return false;
    }
  }
  if (std::memcmp(magic, kBinaryMagic, 8) == 0) {
    return load_binary(path, out, error);
  }
  // A JSON manifest is detected by its first non-whitespace byte.
  std::string text;
  {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      if (error) *error = "cannot open " + path;
      return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    text = ss.str();
  }
  size_t p = 0;
  while (p < text.size() && (text[p] == ' ' || text[p] == '\t' ||
                             text[p] == '\n' || text[p] == '\r')) {
    ++p;
  }
  if (p >= text.size() || text[p] != '{') {
    if (error) *error = "input is neither FOLDBAT1 nor a JSON manifest: " + path;
    return false;
  }
  return load_manifest(path, out, error);
}

}  // namespace foldrecode
