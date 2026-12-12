#include "gsb/reference.hpp"

#include "gsb/json.hpp"

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <limits>
#include <sstream>

namespace gsb {
namespace {

bool readLines(const std::string& path, std::string& error,
               const std::function<bool(const std::string&, uint64_t, std::string&)>& handler) {
  std::ifstream input(path);
  if (!input) {
    error = "cannot open " + path;
    return false;
  }
  std::string line;
  uint64_t line_number = 0;
  while (std::getline(input, line)) {
    ++line_number;
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    const size_t first = line.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
      continue;
    }
    if (!handler(line, line_number, error)) {
      error += " (" + path + ":" + std::to_string(line_number) + ")";
      return false;
    }
  }
  if (!input.eof()) {
    error = "I/O error while reading " + path;
    return false;
  }
  return true;
}

bool getBBox(const JsonValue& object, BBox& bbox, std::string& error) {
  const JsonValue* value = object.find("bbox");
  if (value == nullptr) {
    value = object.find("bounding_box");
  }
  if (value == nullptr || value->isNull()) {
    bbox.valid = false;
    return true;
  }
  if (!value->isArray() || value->array.size() != 4) {
    error = "bbox must be null or [min_x,min_y,max_x,max_y]";
    return false;
  }
  int64_t coordinates[4] = {0, 0, 0, 0};
  for (size_t i = 0; i < 4; ++i) {
    if (!value->array[i].asInt64(coordinates[i])) {
      error = "bbox coordinate is not an integer";
      return false;
    }
  }
  if (coordinates[0] > coordinates[2] || coordinates[1] > coordinates[3]) {
    error = "bbox minimum exceeds maximum";
    return false;
  }
  bbox.valid = true;
  bbox.min_x = coordinates[0];
  bbox.min_y = coordinates[1];
  bbox.max_x = coordinates[2];
  bbox.max_y = coordinates[3];
  return true;
}

bool parseDigest(const JsonValue& value, uint64_t& digest) {
  if (value.isNumber()) {
    int64_t signed_value = 0;
    if (!value.asInt64(signed_value) || signed_value < 0) {
      return false;
    }
    digest = static_cast<uint64_t>(signed_value);
    return true;
  }
  if (!value.isString() || value.string_value.empty()) {
    return false;
  }
  errno = 0;
  char* end = nullptr;
  const unsigned long long parsed =
      std::strtoull(value.string_value.c_str(), &end, 0);
  if (errno != 0 || end == nullptr || *end != '\0') {
    return false;
  }
  digest = static_cast<uint64_t>(parsed);
  return true;
}

}

bool parseRecordState(const std::string& text, RecordState& state) {
  if (text == "COMPLETE" || text == "OK") {
    state = RecordState::Complete;
  } else if (text == "INCOMPLETE" || text == "PENDING") {
    state = RecordState::Incomplete;
  } else if (text == "TRUNCATED") {
    state = RecordState::Incomplete;
  } else if (text == "MISSING_METADATA") {
    state = RecordState::MissingMetadata;
  } else if (text == "EMPTY_OPERATION" || text == "EMPTY") {
    state = RecordState::EmptyOperation;
  } else if (text == "SINGLE_POINT_SUBPATH" || text == "SINGLE_POINT") {
    state = RecordState::SinglePointSubpath;
  } else if (text == "DECLARED_POINT_MISMATCH" || text == "POINT_COUNT_MISMATCH") {
    state = RecordState::DeclaredPointMismatch;
  } else if (text == "INVALID_PATH" || text == "MALFORMED") {
    state = RecordState::InvalidPath;
  } else if (text == "DUPLICATE_CONFLICT" || text == "CONFLICT") {
    state = RecordState::DuplicateConflict;
  } else {
    return false;
  }
  return true;
}

bool loadReferenceFile(const std::string& path, ReferenceMap& references,
                       std::string& error) {
  references.clear();
  return readLines(path, error, [&](const std::string& line, uint64_t line_number,
                                    std::string& parse_error) {
    JsonValue root;
    if (!parseJson(line, root, parse_error) || !root.isObject()) {
      if (parse_error.empty()) {
        parse_error = "reference line is not a JSON object";
      }
      return false;
    }
    const JsonValue* id_value = root.find("record_id");
    if (id_value == nullptr) {
      id_value = root.find("id");
    }
    uint64_t record_id = 0;
    if (id_value == nullptr || !id_value->asUint64(record_id)) {
      parse_error = "reference record_id is missing or invalid";
      return false;
    }

    ReferenceRecord record;
    record.present = true;
    record.source_line = line_number;

    if (const JsonValue* width = root.find("width"); width != nullptr) {
      uint64_t value = 0;
      if (!width->asUint64(value) || value == 0 ||
          value > std::numeric_limits<uint32_t>::max()) {
        parse_error = "reference width is invalid";
        return false;
      }
      record.width = static_cast<uint32_t>(value);
    }
    if (const JsonValue* height = root.find("height"); height != nullptr) {
      uint64_t value = 0;
      if (!height->asUint64(value) || value == 0 ||
          value > std::numeric_limits<uint32_t>::max()) {
        parse_error = "reference height is invalid";
        return false;
      }
      record.height = static_cast<uint32_t>(value);
    }

    const JsonValue* pixels = root.find("valid_pixels");
    if (pixels == nullptr) {
      pixels = root.find("pixel_count");
    }
    if (pixels == nullptr || !pixels->asUint64(record.valid_pixels)) {
      parse_error = "reference valid_pixels is missing or invalid";
      return false;
    }
    if (!getBBox(root, record.bbox, parse_error)) {
      return false;
    }

    if (const JsonValue* digest = root.find("mask_digest"); digest != nullptr) {
      if (!parseDigest(*digest, record.digest)) {
        parse_error = "reference mask_digest is invalid";
        return false;
      }
      record.has_digest = true;
    } else if (const JsonValue* digest2 = root.find("digest"); digest2 != nullptr) {
      if (!parseDigest(*digest2, record.digest)) {
        parse_error = "reference digest is invalid";
        return false;
      }
      record.has_digest = true;
    }

    if (const JsonValue* state = root.find("status"); state != nullptr) {
      if (!state->isString() || !parseRecordState(state->string_value, record.declared_state)) {
        parse_error = "reference status is invalid";
        return false;
      }
      record.has_declared_state = true;
    }
    if (const JsonValue* flags = root.find("flags"); flags != nullptr) {
      if (!flags->isArray()) {
        parse_error = "reference flags must be an array";
        return false;
      }
      for (const JsonValue& flag : flags->array) {
        if (!flag.isString()) {
          parse_error = "reference flag is not a string";
          return false;
        }
        record.flags.push_back(flag.string_value);
      }
    }

    const auto existing = references.find(record_id);
    if (existing != references.end()) {
      bool conflict = false;
      if (existing->second.valid_pixels != record.valid_pixels ||
          existing->second.bbox != record.bbox ||
          existing->second.width != record.width ||
          existing->second.height != record.height ||
          existing->second.has_declared_state != record.has_declared_state ||
          (record.has_declared_state &&
           existing->second.declared_state != record.declared_state) ||
          existing->second.has_digest != record.has_digest ||
          (record.has_digest && existing->second.digest != record.digest)) {
        conflict = true;
      }
      if (conflict) {
        parse_error = "conflicting duplicate reference for record " +
                      std::to_string(record_id);
        return false;
      }
      return true;
    }
    references.emplace(record_id, std::move(record));
    return true;
  });
}

bool loadAllowlistFile(const std::string& path, Allowlist& allowlist,
                       std::string& error) {
  allowlist.clear();
  return readLines(path, error, [&](const std::string& line, uint64_t,
                                    std::string& parse_error) {
    const size_t first = line.find_first_not_of(" \t");
    if (first == std::string::npos) {
      return true;
    }
    if (line[first] == '{') {
      JsonValue root;
      if (!parseJson(line, root, parse_error) || !root.isObject()) {
        if (parse_error.empty()) {
          parse_error = "allowlist line is not a JSON object";
        }
        return false;
      }
      const JsonValue* id_value = root.find("record_id");
      if (id_value == nullptr) {
        id_value = root.find("id");
      }
      uint64_t record_id = 0;
      if (id_value == nullptr || !id_value->asUint64(record_id)) {
        parse_error = "allowlist record_id is missing or invalid";
        return false;
      }
      if (const JsonValue* presentable = root.find("presentable");
          presentable != nullptr) {
        if (!presentable->isBool()) {
          parse_error = "allowlist presentable must be boolean";
          return false;
        }
        if (!presentable->boolean) {
          return true;
        }
      }
      allowlist.insert(record_id);
      return true;
    }

    std::string text = line.substr(first);
    const size_t comma = text.find(',');
    if (comma != std::string::npos) {
      text.resize(comma);
    }
    const size_t last = text.find_last_not_of(" \t");
    if (last != std::string::npos) {
      text.resize(last + 1);
    }
    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
    if (errno != 0 || end == nullptr || *end != '\0' || text.empty()) {
      parse_error = "allowlist line is neither a JSON object nor a record id";
      return false;
    }
    allowlist.insert(static_cast<uint64_t>(parsed));
    return true;
  });
}

}
