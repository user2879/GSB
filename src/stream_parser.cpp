#include "railrect/stream_parser.hpp"

#include "railrect/codec.hpp"

#include <cctype>
#include <cstdint>
#include <utility>

namespace railrect {

namespace {

bool splitKeyValue(const StreamParser::Token& token, std::string& key,
                   std::string& value, std::size_t& equal_pos) {
  equal_pos = token.text.find('=');
  if (equal_pos == std::string::npos || equal_pos == 0) return false;
  key = token.text.substr(0, equal_pos);
  value = token.text.substr(equal_pos + 1);
  for (char& c : key) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return true;
}

const StreamParser::Token* findKeyToken(const std::vector<StreamParser::Token>& tokens,
                                        const std::string& key) {
  for (const auto& token : tokens) {
    std::string actual_key;
    std::string value;
    std::size_t equal_pos = 0;
    if (splitKeyValue(token, actual_key, value, equal_pos) && actual_key == key) {
      return &token;
    }
  }
  return nullptr;
}

std::string tokenRawValue(const StreamParser::Token& token) {
  std::string key;
  std::string value;
  std::size_t equal_pos = 0;
  splitKeyValue(token, key, value, equal_pos);
  return value;
}

std::uint64_t tokenValueOffset(const std::uint64_t line_start,
                               const StreamParser::Token& token) {
  std::string key;
  std::string value;
  std::size_t equal_pos = 0;
  splitKeyValue(token, key, value, equal_pos);
  return line_start + static_cast<std::uint64_t>(token.start + equal_pos + 1);
}

std::string decodeField(CommandRecord& command, const std::string& raw,
                        std::uint64_t value_offset, std::uint64_t line_start,
                        const std::string& field_name) {
  EscapeResult decoded = decodeEscapes(raw);
  if (!decoded.ok) {
    command.findings.push_back({
        kStatusBadEscape, field_name + ": " + decoded.error,
        value_offset + decoded.error_offset, line_start});
    if (!command.has_error_offset) {
      command.error_offset = value_offset + decoded.error_offset;
      command.has_error_offset = true;
    }
    return {};
  }
  return normalizeChineseText(decoded.text);
}

void addStructuralError(CommandRecord& command, const std::string& message,
                        std::uint64_t line_start) {
  command.findings.push_back({kStatusBadSections, message, line_start, line_start});
  if (!command.has_error_offset) {
    command.error_offset = line_start;
    command.has_error_offset = true;
  }
}

}  // namespace

StreamParser::StreamParser(CommandCallback callback) : callback_(std::move(callback)) {}

void StreamParser::feed(const std::uint8_t* data, std::size_t size) {
  bytes_seen_ += size;

  if (size == 1) {
    const char byte = static_cast<char>(data[0]);
    pending_line_.push_back(byte);
    if (byte != '\n') {
      newline_search_hint_ = pending_line_.size();
      return;
    }

    const std::uint64_t line_start = line_start_offset_;
    const std::size_t newline = pending_line_.size() - 1;
    std::string line = pending_line_.substr(0, newline);
    const std::uint64_t line_end =
        line_start + static_cast<std::uint64_t>(newline + 1);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    processLine(line, line_start, line_end, false);
    pending_line_.clear();
    line_start_offset_ += static_cast<std::uint64_t>(newline + 1);
    newline_search_hint_ = 0;
    return;
  }

  const std::size_t old_pending_size = pending_line_.size();
  pending_line_.append(reinterpret_cast<const char*>(data), size);

  while (true) {
    std::size_t search_from = 0;
    if (newline_search_hint_ <= old_pending_size &&
        newline_search_hint_ < pending_line_.size()) {
      search_from = newline_search_hint_;
    }
    std::size_t newline = pending_line_.find('\n', search_from);
    if (newline == std::string::npos && search_from != 0) {
      newline = pending_line_.find('\n');
    }
    if (newline == std::string::npos) break;

    std::string line = pending_line_.substr(0, newline);
    std::uint64_t line_start = line_start_offset_;
    std::uint64_t line_end = line_start_offset_ + static_cast<std::uint64_t>(newline + 1);
    if (!line.empty() && line.back() == '\r') line.pop_back();

    processLine(line, line_start, line_end, false);
    pending_line_.erase(0, newline + 1);
    line_start_offset_ += static_cast<std::uint64_t>(newline + 1);
    newline_search_hint_ = 0;
  }
  newline_search_hint_ = pending_line_.size();
}

void StreamParser::finish() {
  if (!pending_line_.empty()) {
    std::string line = pending_line_;
    std::uint64_t line_start = line_start_offset_;
    std::uint64_t line_end = line_start + static_cast<std::uint64_t>(line.size());
    if (!line.empty() && line.back() == '\r') line.pop_back();
    processLine(line, line_start, line_end, true);
    pending_line_.clear();
    line_start_offset_ += static_cast<std::uint64_t>(line.size());
  }

  if (in_command_) {
    current_.status = kStatusUnclosed;
    current_.findings.push_back({kStatusUnclosed, "command has no @END marker",
                                 current_.start_offset, current_.start_offset});
    current_.error_offset = current_.start_offset;
    current_.has_error_offset = true;
    current_.end_offset = bytes_seen_;
    emitCurrent();
  }
}

std::vector<StreamParser::Token> StreamParser::splitPipeTokens(
    const std::string& line) const {
  std::vector<Token> tokens;
  std::size_t start = 0;
  for (std::size_t i = 0; i < line.size(); ++i) {
    if (line[i] == '\\' && i + 1 < line.size()) {
      ++i;
      continue;
    }
    if (line[i] == '|') {
      tokens.push_back({line.substr(start, i - start), start});
      start = i + 1;
    }
  }
  tokens.push_back({line.substr(start), start});
  return tokens;
}

void StreamParser::processLine(const std::string& line, std::uint64_t line_start,
                               std::uint64_t line_end, bool final_line) {
  (void)line_end;
  (void)final_line;
  if (line.empty()) return;
  if (line[0] == '#') return;

  std::vector<Token> tokens = splitPipeTokens(line);
  if (tokens.empty() || tokens[0].text.empty()) return;
  const std::string& marker = tokens[0].text;

  if (marker == "@RR1") {
    if (in_command_) {
      current_.status = kStatusUnclosed;
      current_.findings.push_back({kStatusUnclosed,
                                   "next command begins before @END",
                                   current_.start_offset, current_.start_offset});
      current_.error_offset = current_.start_offset;
      current_.has_error_offset = true;
      current_.end_offset = line_start;
      emitCurrent();
    }
    startCommand(tokens, line_start);
    return;
  }

  if (marker == "@END") {
    handleEndMarker(tokens, line_start, line_end);
    return;
  }

  if (!in_command_) return;

  if (marker == "SECTION") {
    handleSection(tokens, line_start);
  } else if (marker == "BLOCK") {
    handleBlock(tokens, line_start);
  } else if (marker == "EVENT") {
    handleEvent(tokens, line_start);
  } else if (marker == "NOTE") {
    const Token* text_token = findKeyToken(tokens, "TEXT");
    if (text_token != nullptr) {
      std::string note = decodeField(current_, tokenRawValue(*text_token),
                                     tokenValueOffset(line_start, *text_token),
                                     line_start, "note");
      if (!note.empty()) {
        if (!current_.note.empty()) current_.note.push_back('\n');
        current_.note += note;
      }
    }
  } else if (marker == "META" || marker == "HEADER") {
    const Token* category = findKeyToken(tokens, "CATEGORY");
    if (category != nullptr) current_.category = tokenRawValue(*category);
    const Token* speed = findKeyToken(tokens, "SPEED");
    if (speed != nullptr) {
      long long value = 0;
      if (parseLeadingInteger(tokenRawValue(*speed), value)) {
        current_.speed_kmh = static_cast<int>(value);
      }
    }
  } else {
    current_.findings.push_back({"UNEXPECTED_LINE", "unknown command line: " + marker,
                                 line_start, line_start});
  }
}

void StreamParser::startCommand(const std::vector<Token>& tokens,
                                std::uint64_t line_start) {
  current_ = CommandRecord{};
  current_.seq = next_sequence_++;
  current_.start_offset = line_start;
  current_.kind = "REVEAL";
  current_.status = kStatusOk;
  in_command_ = true;

  for (std::size_t i = 1; i < tokens.size(); ++i) {
    const Token& token = tokens[i];
    std::string key;
    std::string value;
    std::size_t equal_pos = 0;
    if (!splitKeyValue(token, key, value, equal_pos)) continue;

    if (key == "ID") {
      current_.command_id = value;
    } else if (key == "KIND") {
      current_.kind = value;
      for (char& c : current_.kind) c = static_cast<char>(std::toupper((unsigned char)c));
    } else if (key == "CATEGORY") {
      current_.category = value;
      for (char& c : current_.category) c = static_cast<char>(std::toupper((unsigned char)c));
    } else if (key == "SPEED") {
      long long speed = 0;
      if (parseLeadingInteger(value, speed) && speed >= 0 && speed <= 1000) {
        current_.speed_kmh = static_cast<int>(speed);
      } else {
        addStructuralError(current_, "invalid command speed", line_start);
      }
    }
  }

  if (current_.command_id.empty()) {
    current_.command_id = "UNKNOWN-" + std::to_string(current_.seq);
  }
}

void StreamParser::handleEndMarker(const std::vector<Token>& tokens,
                                  std::uint64_t line_start,
                                  std::uint64_t line_end) {
  if (!in_command_) return;
  const Token* id_token = findKeyToken(tokens, "ID");
  if (id_token != nullptr) {
    std::string end_id = tokenRawValue(*id_token);
    if (!end_id.empty() && !current_.command_id.empty() && end_id != current_.command_id) {
      current_.findings.push_back({"COMMAND_ID_MISMATCH",
                                   "begin id " + current_.command_id +
                                       " does not match end id " + end_id,
                                   line_start, line_start});
    }
  }
  current_.end_offset = line_end;

  for (const Finding& finding : current_.findings) {
    if (finding.category == kStatusBadEscape) {
      current_.status = kStatusBadEscape;
      break;
    }
    if (finding.category == kStatusBadSections) {
      current_.status = kStatusBadSections;
      break;
    }
  }

  if (current_.status == kStatusOk) {
    if (current_.kind == "CORRECTION") {
      if (current_.category.empty()) current_.category = "CORRECTION";
    } else if (current_.kind == "CANCELLATION") {
      if (current_.category.empty()) current_.category = "CANCELLATION";
    } else if (current_.category.empty()) {
      if (!current_.sections.empty() && !current_.blocks.empty()) {
        current_.category = "SPEED_BLOCK";
      } else if (!current_.sections.empty()) {
        current_.category = "SPEED_LIMIT";
      } else if (!current_.blocks.empty()) {
        current_.category = "BLOCKADE";
      } else {
        current_.category = "HEADER_ONLY";
      }
    }

    for (Section& section : current_.sections) {
      if (section.speed_kmh < 0) section.speed_kmh = current_.speed_kmh;
    }
  }

  emitCurrent();
}

void StreamParser::handleSection(const std::vector<Token>& tokens,
                                 std::uint64_t line_start) {
  Section section;
  section.offset = line_start;
  bool valid = true;
  bool escape_error = false;

  auto decodedValue = [&](const char* key, const std::string& field) -> std::string {
    const Token* token = findKeyToken(tokens, key);
    if (token == nullptr) return {};
    std::string decoded = decodeField(current_, tokenRawValue(*token),
                                      tokenValueOffset(line_start, *token),
                                      line_start, field);
    if (decoded.empty() && !tokenRawValue(*token).empty()) escape_error = true;
    return decoded;
  };

  const Token* id_token = findKeyToken(tokens, "ID");
  if (id_token != nullptr) section.section_id = tokenRawValue(*id_token);
  section.line = decodedValue("LINE", "line");
  section.from_station = decodedValue("FROM", "from_station");
  if (section.from_station.empty()) section.from_station = decodedValue("FROM_STATION", "from_station");
  section.to_station = decodedValue("TO", "to_station");
  if (section.to_station.empty()) section.to_station = decodedValue("TO_STATION", "to_station");

  const Token* start_token = findKeyToken(tokens, "START");
  if (start_token == nullptr) start_token = findKeyToken(tokens, "START_M");
  if (start_token != nullptr) {
    if (!parseMileageMeters(tokenRawValue(*start_token), section.start_m)) {
      addStructuralError(current_, "invalid section start mileage", line_start);
      valid = false;
    }
  } else {
    addStructuralError(current_, "missing section start mileage", line_start);
    valid = false;
  }

  const Token* end_token = findKeyToken(tokens, "END");
  if (end_token == nullptr) end_token = findKeyToken(tokens, "END_M");
  if (end_token != nullptr) {
    if (!parseMileageMeters(tokenRawValue(*end_token), section.end_m)) {
      addStructuralError(current_, "invalid section end mileage", line_start);
      valid = false;
    }
  } else {
    addStructuralError(current_, "missing section end mileage", line_start);
    valid = false;
  }

  const Token* speed_token = findKeyToken(tokens, "SPEED");
  if (speed_token != nullptr) {
    long long speed = 0;
    if (parseLeadingInteger(tokenRawValue(*speed_token), speed) && speed >= 0 &&
        speed <= 1000) {
      section.speed_kmh = static_cast<int>(speed);
    } else {
      addStructuralError(current_, "invalid section speed", line_start);
      valid = false;
    }
  }

  if (section.line.empty() || section.from_station.empty() || section.to_station.empty()) {
    addStructuralError(current_, "section requires line and station names", line_start);
    valid = false;
  }
  if (section.end_m < section.start_m) {
    addStructuralError(current_, "section end mileage precedes start mileage", line_start);
    valid = false;
  }
  if (escape_error) valid = false;

  if (valid) current_.sections.push_back(std::move(section));
}

void StreamParser::handleBlock(const std::vector<Token>& tokens,
                               std::uint64_t line_start) {
  BlockInterval block;
  block.offset = line_start;
  bool valid = true;
  bool escape_error = false;

  const Token* id_token = findKeyToken(tokens, "ID");
  if (id_token != nullptr) block.block_id = tokenRawValue(*id_token);

  auto decodedValue = [&](const char* key, const std::string& field) -> std::string {
    const Token* token = findKeyToken(tokens, key);
    if (token == nullptr) return {};
    std::string decoded = decodeField(current_, tokenRawValue(*token),
                                      tokenValueOffset(line_start, *token),
                                      line_start, field);
    if (decoded.empty() && !tokenRawValue(*token).empty()) escape_error = true;
    return decoded;
  };

  block.line = decodedValue("LINE", "line");
  block.from_station = decodedValue("FROM", "from_station");
  if (block.from_station.empty()) block.from_station = decodedValue("FROM_STATION", "from_station");
  block.to_station = decodedValue("TO", "to_station");
  if (block.to_station.empty()) block.to_station = decodedValue("TO_STATION", "to_station");
  block.reason = decodedValue("REASON", "reason");

  const Token* start_token = findKeyToken(tokens, "START");
  if (start_token == nullptr) start_token = findKeyToken(tokens, "START_M");
  if (start_token != nullptr) {
    if (!parseMileageMeters(tokenRawValue(*start_token), block.start_m)) {
      addStructuralError(current_, "invalid blockade start mileage", line_start);
      valid = false;
    }
  } else {
    addStructuralError(current_, "missing blockade start mileage", line_start);
    valid = false;
  }

  const Token* end_token = findKeyToken(tokens, "END");
  if (end_token == nullptr) end_token = findKeyToken(tokens, "END_M");
  if (end_token != nullptr) {
    if (!parseMileageMeters(tokenRawValue(*end_token), block.end_m)) {
      addStructuralError(current_, "invalid blockade end mileage", line_start);
      valid = false;
    }
  } else {
    addStructuralError(current_, "missing blockade end mileage", line_start);
    valid = false;
  }

  if (block.line.empty() || block.from_station.empty() || block.to_station.empty()) {
    addStructuralError(current_, "blockade requires line and station names", line_start);
    valid = false;
  }
  if (block.end_m < block.start_m) {
    addStructuralError(current_, "blockade end mileage precedes start mileage", line_start);
    valid = false;
  }
  if (escape_error) valid = false;

  if (valid) current_.blocks.push_back(std::move(block));
}

void StreamParser::handleEvent(const std::vector<Token>& tokens,
                               std::uint64_t line_start) {
  Event event;
  event.offset = line_start;

  const Token* seq_token = findKeyToken(tokens, "SEQ");
  if (seq_token != nullptr) {
    long long seq = 0;
    if (parseLeadingInteger(tokenRawValue(*seq_token), seq)) event.seq = static_cast<int>(seq);
  }

  const Token* op_token = findKeyToken(tokens, "OP");
  if (op_token != nullptr) {
    event.op = tokenRawValue(*op_token);
    for (char& c : event.op) c = static_cast<char>(std::toupper((unsigned char)c));
  }

  const Token* target_token = findKeyToken(tokens, "TARGET");
  if (target_token != nullptr) event.target = tokenRawValue(*target_token);

  const Token* section_token = findKeyToken(tokens, "SECTION");
  if (section_token == nullptr) section_token = findKeyToken(tokens, "SECTION_ID");
  if (section_token != nullptr) event.section_id = tokenRawValue(*section_token);

  const Token* field_token = findKeyToken(tokens, "FIELD");
  if (field_token != nullptr) {
    event.field = tokenRawValue(*field_token);
    for (char& c : event.field) c = static_cast<char>(std::tolower((unsigned char)c));
  }

  const Token* value_token = findKeyToken(tokens, "VALUE");
  if (value_token != nullptr) {
    event.value = decodeField(current_, tokenRawValue(*value_token),
                              tokenValueOffset(line_start, *value_token),
                              line_start, "event value");
  }

  if (event.op.empty()) {
    addStructuralError(current_, "event requires OP", line_start);
  }
  current_.events.push_back(std::move(event));
}

void StreamParser::emitCurrent() {
  if (callback_) callback_(std::move(current_));
  current_ = CommandRecord{};
  in_command_ = false;
}

}  // namespace railrect
