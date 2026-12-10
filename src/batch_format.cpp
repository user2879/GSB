#include "batch_format.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace blade {

namespace {

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
constexpr bool kHostLittleEndian = true;
#else
constexpr bool kHostLittleEndian = false;
#endif

void putU32Little(char* destination, std::uint32_t value) {
  destination[0] = static_cast<char>(value & 0xffu);
  destination[1] = static_cast<char>((value >> 8) & 0xffu);
  destination[2] = static_cast<char>((value >> 16) & 0xffu);
  destination[3] = static_cast<char>((value >> 24) & 0xffu);
}

std::uint32_t getU32Little(const char* source) {
  return static_cast<std::uint32_t>(static_cast<unsigned char>(source[0])) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(source[1])) << 8) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(source[2])) << 16) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(source[3])) << 24);
}

void putU64Little(char* destination, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    destination[i] = static_cast<char>((value >> (8 * i)) & 0xffULL);
  }
}

std::uint64_t getU64Little(const char* source) {
  std::uint64_t value = 0;
  for (int i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(static_cast<unsigned char>(source[i])) << (8 * i);
  }
  return value;
}

void putF64Little(char* destination, double value) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(value));
  putU64Little(destination, bits);
}

double getF64Little(const char* source) {
  const std::uint64_t bits = getU64Little(source);
  double value = 0.0;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

void decodeDoubles(const char* source, std::vector<double>& destination) {
  if (kHostLittleEndian) {
    std::memcpy(destination.data(), source, destination.size() * sizeof(double));
  } else {
    for (std::size_t i = 0; i < destination.size(); ++i) {
      destination[i] = getF64Little(source + i * 8);
    }
  }
}

void decodeInt64(const char* source, std::vector<std::int64_t>& destination) {
  if (kHostLittleEndian) {
    std::memcpy(destination.data(), source, destination.size() * sizeof(std::int64_t));
  } else {
    for (std::size_t i = 0; i < destination.size(); ++i) {
      destination[i] = static_cast<std::int64_t>(getU64Little(source + i * 8));
    }
  }
}

}  // namespace

BatchReader::BatchReader(const std::string& path) {
  stream_.open(path, std::ios::binary);
  if (!stream_) {
    error_ = "cannot open batch file: " + path;
    return;
  }
  stream_buffer_.resize(1 << 20);
  stream_.rdbuf()->pubsetbuf(stream_buffer_.data(),
                             static_cast<std::streamsize>(stream_buffer_.size()));
}

bool BatchReader::good() const { return stream_.good() || stream_.eof(); }
const std::string& BatchReader::error() const { return error_; }
const BatchHeader& BatchReader::header() const { return header_; }

std::uint64_t BatchReader::tell() {
  const auto position = stream_.tellg();
  return position < 0 ? 0 : static_cast<std::uint64_t>(position);
}

bool BatchReader::readExact(void* destination, std::size_t bytes) {
  if (bytes == 0) return true;
  stream_.read(static_cast<char*>(destination), static_cast<std::streamsize>(bytes));
  if (stream_.gcount() != static_cast<std::streamsize>(bytes) || !stream_) {
    error_ = "unexpected end of batch file";
    return false;
  }
  return true;
}

bool BatchReader::readU8(std::uint8_t& value) {
  char byte = 0;
  if (!readExact(&byte, 1)) return false;
  value = static_cast<std::uint8_t>(byte);
  return true;
}

bool BatchReader::readU32(std::uint32_t& value) {
  char bytes[4] = {};
  if (!readExact(bytes, sizeof(bytes))) return false;
  value = getU32Little(bytes);
  return true;
}

bool BatchReader::readHeader() {
  char magic[8] = {};
  if (!readExact(magic, sizeof(magic))) return false;
  if (std::memcmp(magic, kBatchMagic, sizeof(magic)) != 0) {
    error_ = "bad batch magic; expected BLDBATCH container";
    return false;
  }
  if (!readU32(header_.version) || !readU32(header_.model_count) ||
      !readU32(header_.header_size) || !readU32(header_.flags)) {
    return false;
  }
  if (header_.version != kFormatVersion || header_.header_size != kBatchHeaderSize) {
    error_ = "unsupported batch container version or header size";
    return false;
  }
  char reserved[8] = {};
  return readExact(reserved, sizeof(reserved));
}

bool decodeRawRecord(const RawBatchRecord& record, ModelInput& parsed,
                     std::string& error) {
  const std::uint32_t record_size = record.record_size;
  const std::uint32_t id_length = record.id_length;
  const std::uint32_t node_count = record.node_count;
  const std::uint16_t half_width = record.half_width;
  const std::uint8_t weight_kind = record.weight_kind;
  const std::uint8_t storage_layout = record.storage_layout;
  const double weighted_baseline = record.weighted_baseline;
  const std::uint32_t coefficient_count = record.coefficient_count;
  const std::uint32_t weight_count = record.weight_count;

  if (record_size < kRecordHeaderSize ||
      record_size > 256u * 1024u * 1024u) {
    error = "invalid model record size";
    return false;
  }
  if (node_count == 0 || node_count > 100000 || half_width < 2 ||
      half_width > 7 || storage_layout != 0 || id_length > 4096) {
    error = "model header violates supported scale/band/layout contract";
    return false;
  }
  const std::uint32_t expected_coefficients =
      node_count * (2u * static_cast<std::uint32_t>(half_width) + 1u);
  if (coefficient_count != expected_coefficients ||
      (weight_count != 0 && weight_count != node_count)) {
    error = "model array counts do not match node count and half-width";
    return false;
  }

  const std::size_t payload_bytes =
      static_cast<std::size_t>(record_size) - kRecordHeaderSize;
  if (record.payload.size() != payload_bytes) {
    error = "raw record payload length mismatch";
    return false;
  }

  const std::size_t expected_payload =
      static_cast<std::size_t>(id_length) +
      static_cast<std::size_t>(node_count) * sizeof(std::int64_t) +
      static_cast<std::size_t>(coefficient_count) * sizeof(double) +
      static_cast<std::size_t>(node_count) * sizeof(double) +
      (weight_count == node_count
           ? static_cast<std::size_t>(node_count) * sizeof(double)
           : 0);
  if (payload_bytes != expected_payload) {
    error = "model record payload length mismatch";
    return false;
  }

  const char* payload = record.payload.data();
  std::size_t offset = 0;

  if (id_length != 0) {
    parsed.model_id.assign(payload + offset, id_length);
  }
  offset += id_length;

  parsed.node_count = node_count;
  parsed.half_width = static_cast<std::uint8_t>(half_width);
  parsed.weight_kind = weight_kind;
  parsed.weighted_baseline = weighted_baseline;
  parsed.coefficient_stride = 2u * half_width + 1u;

  parsed.node_ids.resize(node_count);
  decodeInt64(payload + offset, parsed.node_ids);
  offset += static_cast<std::size_t>(node_count) * sizeof(std::int64_t);

  parsed.coefficients.resize(coefficient_count);
  decodeDoubles(payload + offset, parsed.coefficients);
  offset += static_cast<std::size_t>(coefficient_count) * sizeof(double);

  parsed.rhs.resize(node_count);
  decodeDoubles(payload + offset, parsed.rhs);
  offset += static_cast<std::size_t>(node_count) * sizeof(double);

  if (weight_count == node_count) {
    parsed.weights.resize(node_count);
    decodeDoubles(payload + offset, parsed.weights);
    offset += static_cast<std::size_t>(node_count) * sizeof(double);
  }

  if (offset != payload_bytes) {
    error = "model record payload length mismatch";
    return false;
  }
  return true;
}

bool readAllFd(int fd, std::uint64_t offset, void* destination,
               std::size_t bytes, std::string& error) {
  auto* cursor = static_cast<unsigned char*>(destination);
  std::size_t remaining = bytes;
  std::uint64_t current_offset = offset;
  while (remaining > 0) {
    const ssize_t transferred =
        ::pread(fd, cursor, remaining, static_cast<off_t>(current_offset));
    if (transferred < 0) {
      if (errno == EINTR) continue;
      error = "pread failed at offset " + std::to_string(offset) +
              ": " + std::strerror(errno);
      return false;
    }
    if (transferred == 0) {
      error = "unexpected end of batch file at offset " +
              std::to_string(current_offset);
      return false;
    }
    cursor += static_cast<std::size_t>(transferred);
    remaining -= static_cast<std::size_t>(transferred);
    current_offset += static_cast<std::uint64_t>(transferred);
  }
  return true;
}

bool writeAllFd(int fd, const void* source, std::size_t bytes,
                std::string& error) {
  const auto* cursor = static_cast<const unsigned char*>(source);
  std::size_t remaining = bytes;
  while (remaining > 0) {
    const ssize_t transferred = ::write(fd, cursor, remaining);
    if (transferred < 0) {
      if (errno == EINTR) continue;
      error = std::string("write failed: ") + std::strerror(errno);
      return false;
    }
    if (transferred == 0) {
      error = "write made no progress";
      return false;
    }
    cursor += static_cast<std::size_t>(transferred);
    remaining -= static_cast<std::size_t>(transferred);
  }
  return true;
}

bool scanBatchFile(int fd, BatchHeader& header,
                   std::vector<RecordLocation>& records,
                   std::string& error) {
  struct stat file_stat {};
  if (::fstat(fd, &file_stat) != 0) {
    error = std::string("fstat failed: ") + std::strerror(errno);
    return false;
  }
  const std::uint64_t file_size =
      static_cast<std::uint64_t>(file_stat.st_size);

  char header_bytes[kBatchHeaderSize];
  if (!readAllFd(fd, 0, header_bytes, sizeof(header_bytes), error)) return false;
  if (std::memcmp(header_bytes, kBatchMagic, sizeof(kBatchMagic)) != 0) {
    error = "bad batch magic; expected BLDBATCH container";
    return false;
  }
  header.version = getU32Little(header_bytes + 8);
  header.model_count = getU32Little(header_bytes + 12);
  header.header_size = getU32Little(header_bytes + 16);
  header.flags = getU32Little(header_bytes + 20);
  if (header.version != kFormatVersion ||
      header.header_size != kBatchHeaderSize) {
    error = "unsupported batch container version or header size";
    return false;
  }
  if (header.model_count == 0) {
    error = "batch contains no models";
    return false;
  }

  records.clear();
  records.reserve(header.model_count);
  std::uint64_t position = kBatchHeaderSize;
  for (std::uint32_t index = 0; index < header.model_count; ++index) {
    char record_header[kRecordHeaderSize];
    if (position + sizeof(record_header) > file_size) {
      error = "truncated record header for model index " +
              std::to_string(index);
      return false;
    }
    if (!readAllFd(fd, position, record_header, sizeof(record_header), error)) {
      return false;
    }

    RecordLocation location;
    location.header_offset = position;
    location.record_size = getU32Little(record_header + 0);
    location.id_length = getU32Little(record_header + 4);
    location.node_count = getU32Little(record_header + 8);
    location.half_width =
        static_cast<std::uint16_t>(static_cast<unsigned char>(record_header[12]) |
                                   (static_cast<unsigned char>(record_header[13]) << 8));
    location.weight_kind = static_cast<std::uint8_t>(record_header[14]);
    location.storage_layout = static_cast<std::uint8_t>(record_header[15]);
    location.weighted_baseline = getF64Little(record_header + 16);
    location.coefficient_count = getU32Little(record_header + 24);
    location.weight_count = getU32Little(record_header + 28);

    if (location.record_size < kRecordHeaderSize ||
        location.record_size > 256u * 1024u * 1024u) {
      error = "model " + std::to_string(index) + ": invalid record size";
      return false;
    }
    if (location.node_count == 0 || location.node_count > 100000 ||
        location.half_width < 2 || location.half_width > 7 ||
        location.storage_layout != 0 || location.id_length > 4096) {
      error = "model " + std::to_string(index) +
              ": header violates supported scale/band/layout contract";
      return false;
    }
    const std::uint32_t expected_coefficients =
        location.node_count *
        (2u * static_cast<std::uint32_t>(location.half_width) + 1u);
    if (location.coefficient_count != expected_coefficients ||
        (location.weight_count != 0 &&
         location.weight_count != location.node_count)) {
      error = "model " + std::to_string(index) +
              ": array counts do not match node count and half-width";
      return false;
    }
    const std::size_t expected_payload =
        static_cast<std::size_t>(location.id_length) +
        static_cast<std::size_t>(location.node_count) * sizeof(std::int64_t) +
        static_cast<std::size_t>(location.coefficient_count) * sizeof(double) +
        static_cast<std::size_t>(location.node_count) * sizeof(double) +
        (location.weight_count == location.node_count
             ? static_cast<std::size_t>(location.node_count) * sizeof(double)
             : 0);
    if (static_cast<std::size_t>(location.record_size) !=
        kRecordHeaderSize + expected_payload) {
      error = "model " + std::to_string(index) +
              ": record size does not match payload layout";
      return false;
    }
    if (position + location.record_size > file_size) {
      error = "model " + std::to_string(index) +
              ": record extends past end of batch file";
      return false;
    }

    location.payload_offset = location.header_offset + kRecordHeaderSize;
    records.push_back(location);
    position += location.record_size;
  }
  if (position != file_size) {
    error = "batch file has trailing bytes or is truncated";
    return false;
  }
  return true;
}

bool loadModelRecord(int fd, const RecordLocation& record, ModelInput& model,
                     std::string& error) {
  model.model_id.assign(record.id_length, '\0');
  if (record.id_length != 0 &&
      !readAllFd(fd, record.payload_offset, model.model_id.data(),
                 record.id_length, error)) {
    return false;
  }

  model.node_count = record.node_count;
  model.half_width = static_cast<std::uint8_t>(record.half_width);
  model.weight_kind = record.weight_kind;
  model.weighted_baseline = record.weighted_baseline;
  model.coefficient_stride =
      2u * static_cast<std::uint32_t>(record.half_width) + 1u;

  std::uint64_t offset = record.payload_offset + record.id_length;
  const std::uint32_t n = record.node_count;

  model.node_ids.resize(n);
  if (!readAllFd(fd, offset, model.node_ids.data(),
                 static_cast<std::size_t>(n) * sizeof(std::int64_t), error)) {
    return false;
  }
  offset += static_cast<std::uint64_t>(n) * sizeof(std::int64_t);

  model.coefficients.resize(record.coefficient_count);
  if (kHostLittleEndian) {
    if (!readAllFd(fd, offset, model.coefficients.data(),
                   static_cast<std::size_t>(record.coefficient_count) *
                       sizeof(double),
                   error)) {
      return false;
    }
  } else {
    std::vector<char> raw(
        static_cast<std::size_t>(record.coefficient_count) * sizeof(double));
    if (!readAllFd(fd, offset, raw.data(), raw.size(), error)) return false;
    decodeDoubles(raw.data(), model.coefficients);
  }
  offset += static_cast<std::uint64_t>(record.coefficient_count) * sizeof(double);

  model.rhs.resize(n);
  if (kHostLittleEndian) {
    if (!readAllFd(fd, offset, model.rhs.data(),
                   static_cast<std::size_t>(n) * sizeof(double), error)) {
      return false;
    }
  } else {
    std::vector<char> raw(static_cast<std::size_t>(n) * sizeof(double));
    if (!readAllFd(fd, offset, raw.data(), raw.size(), error)) return false;
    decodeDoubles(raw.data(), model.rhs);
  }
  offset += static_cast<std::uint64_t>(n) * sizeof(double);

  if (record.weight_count == n) {
    model.weights.resize(n);
    if (kHostLittleEndian) {
      if (!readAllFd(fd, offset, model.weights.data(),
                     static_cast<std::size_t>(n) * sizeof(double), error)) {
        return false;
      }
    } else {
      std::vector<char> raw(static_cast<std::size_t>(n) * sizeof(double));
      if (!readAllFd(fd, offset, raw.data(), raw.size(), error)) return false;
      decodeDoubles(raw.data(), model.weights);
    }
  } else {
    model.weights.clear();
  }
  return true;
}

std::string encodeSolutionHeader(std::uint32_t model_count) {
  std::string encoded;
  encoded.reserve(sizeof(kSolutionMagic) + 2 * sizeof(std::uint32_t));
  encoded.append(kSolutionMagic, sizeof(kSolutionMagic));
  char bytes[4];
  putU32Little(bytes, kFormatVersion);
  encoded.append(bytes, sizeof(bytes));
  putU32Little(bytes, model_count);
  encoded.append(bytes, sizeof(bytes));
  return encoded;
}

std::string encodeSolutionRecord(std::uint32_t input_index,
                                 const std::string& model_id,
                                 std::uint32_t node_count,
                                 const SolveResult& result) {
  const bool solved = isSolvable(result.status);
  std::string encoded;
  encoded.reserve(24 + model_id.size() +
                  (solved ? static_cast<std::size_t>(node_count) * sizeof(double) : 0));
  char bytes[8];
  putU32Little(bytes, input_index);
  encoded.append(bytes, 4);
  putU32Little(bytes, static_cast<std::uint32_t>(model_id.size()));
  encoded.append(bytes, 4);
  putU32Little(bytes, node_count);
  encoded.append(bytes, 4);
  putU32Little(bytes, static_cast<std::uint32_t>(result.status));
  encoded.append(bytes, 4);
  putF64Little(bytes, result.relative_residual);
  encoded.append(bytes, 8);
  if (!model_id.empty()) encoded.append(model_id);
  if (solved) {
    if (result.solution.size() != node_count) {
      return {};
    }
    if (kHostLittleEndian) {
      encoded.append(reinterpret_cast<const char*>(result.solution.data()),
                     result.solution.size() * sizeof(double));
    } else {
      for (double value : result.solution) {
        putF64Little(bytes, value);
        encoded.append(bytes, 8);
      }
    }
  }
  return encoded;
}

bool BatchReader::readRawRecord(RawBatchRecord& record) {
  char header[kRecordHeaderSize];
  if (!readExact(header, sizeof(header))) return false;

  record.record_size = getU32Little(header + 0);
  record.id_length = getU32Little(header + 4);
  record.node_count = getU32Little(header + 8);
  record.half_width =
      static_cast<std::uint16_t>(static_cast<unsigned char>(header[12]) |
                                 (static_cast<unsigned char>(header[13]) << 8));
  record.weight_kind = static_cast<std::uint8_t>(header[14]);
  record.storage_layout = static_cast<std::uint8_t>(header[15]);
  record.weighted_baseline = getF64Little(header + 16);
  record.coefficient_count = getU32Little(header + 24);
  record.weight_count = getU32Little(header + 28);
  const std::uint32_t flags = getU32Little(header + 32);
  const std::uint32_t reserved = getU32Little(header + 36);
  (void)flags;
  (void)reserved;

  if (record.record_size < kRecordHeaderSize ||
      record.record_size > 256u * 1024u * 1024u) {
    error_ = "invalid model record size";
    return false;
  }

  const std::size_t payload_bytes =
      static_cast<std::size_t>(record.record_size) - kRecordHeaderSize;
  record.payload.resize(payload_bytes);
  if (payload_bytes != 0 &&
      !readExact(record.payload.data(), payload_bytes)) {
    return false;
  }
  return true;
}

bool BatchReader::readModel(ModelInput& model) {
  RawBatchRecord record;
  if (!readRawRecord(record)) return false;
  std::string decode_error;
  if (!decodeRawRecord(record, model, decode_error)) {
    error_ = decode_error;
    return false;
  }
  return true;
}


BatchWriter::BatchWriter(const std::string& path) {
  std::filesystem::create_directories(std::filesystem::path(path).parent_path());
  stream_.open(path, std::ios::binary | std::ios::trunc);
  if (!stream_) {
    error_ = "cannot create batch file: " + path;
    return;
  }
  write_buffer_.resize(1 << 20);
  stream_.rdbuf()->pubsetbuf(write_buffer_.data(),
                             static_cast<std::streamsize>(write_buffer_.size()));
}

bool BatchWriter::good() const { return static_cast<bool>(stream_); }
const std::string& BatchWriter::error() const { return error_; }

bool BatchWriter::writeExact(const void* source, std::size_t bytes) {
  if (bytes == 0) return true;
  stream_.write(static_cast<const char*>(source), static_cast<std::streamsize>(bytes));
  if (!stream_) {
    error_ = "failed writing batch file";
    return false;
  }
  return true;
}

bool BatchWriter::writeU8(std::uint8_t value) {
  char byte = static_cast<char>(value);
  return writeExact(&byte, 1);
}

bool BatchWriter::writeU32(std::uint32_t value) {
  char bytes[4];
  putU32Little(bytes, value);
  return writeExact(bytes, sizeof(bytes));
}

bool BatchWriter::writeU64(std::uint64_t value) {
  char bytes[8];
  putU64Little(bytes, value);
  return writeExact(bytes, sizeof(bytes));
}

bool BatchWriter::writeF64(double value) {
  char bytes[8];
  putF64Little(bytes, value);
  return writeExact(bytes, sizeof(bytes));
}

bool BatchWriter::writeHeader(std::uint32_t model_count) {
  static const char kZeroReserved[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  return writeExact(kBatchMagic, sizeof(kBatchMagic)) &&
         writeU32(kFormatVersion) && writeU32(model_count) &&
         writeU32(kBatchHeaderSize) && writeU32(0) &&
         writeExact(kZeroReserved, sizeof(kZeroReserved));
}

bool BatchWriter::writeModel(const ModelInput& model) {
  const std::uint32_t id_length = static_cast<std::uint32_t>(model.model_id.size());
  const std::uint32_t coefficient_count =
      static_cast<std::uint32_t>(model.coefficients.size());
  const std::uint32_t weight_count =
      static_cast<std::uint32_t>(model.weights.size());
  const std::uint32_t record_size =
      kRecordHeaderSize + id_length +
      static_cast<std::uint32_t>(model.node_count * sizeof(std::int64_t)) +
      coefficient_count * static_cast<std::uint32_t>(sizeof(double)) +
      static_cast<std::uint32_t>(model.node_count * sizeof(double)) +
      weight_count * static_cast<std::uint32_t>(sizeof(double));

  if (!writeU32(record_size) || !writeU32(id_length) ||
      !writeU32(model.node_count)) {
    return false;
  }
  char width_bytes[2];
  width_bytes[0] = static_cast<char>(model.half_width & 0xffu);
  width_bytes[1] = static_cast<char>((model.half_width >> 8) & 0xffu);
  if (!writeExact(width_bytes, 2)) return false;
  if (!writeU8(model.weight_kind) || !writeU8(0)) return false;
  if (!writeF64(model.weighted_baseline) ||
      !writeU32(coefficient_count) || !writeU32(weight_count) ||
      !writeU32(0) || !writeU32(0)) {
    return false;
  }
  if (id_length != 0 && !writeExact(model.model_id.data(), id_length)) return false;
  if (!model.node_ids.empty() &&
      !writeExact(model.node_ids.data(),
                  model.node_ids.size() * sizeof(std::int64_t))) {
    return false;
  }
  if (!model.coefficients.empty() &&
      !writeExact(model.coefficients.data(),
                  model.coefficients.size() * sizeof(double))) {
    return false;
  }
  if (!model.rhs.empty() &&
      !writeExact(model.rhs.data(), model.rhs.size() * sizeof(double))) {
    return false;
  }
  if (!model.weights.empty() &&
      !writeExact(model.weights.data(), model.weights.size() * sizeof(double))) {
    return false;
  }
  return static_cast<bool>(stream_);
}

SolutionWriter::SolutionWriter(const std::string& path, std::uint32_t model_count) {
  std::filesystem::create_directories(std::filesystem::path(path).parent_path());
  stream_.open(path, std::ios::binary | std::ios::trunc);
  if (!stream_) {
    error_ = "cannot create solution file: " + path;
    return;
  }
  write_buffer_.resize(1 << 20);
  stream_.rdbuf()->pubsetbuf(write_buffer_.data(),
                             static_cast<std::streamsize>(write_buffer_.size()));
  if (!writeExact(kSolutionMagic, sizeof(kSolutionMagic)) ||
      !writeU32(kFormatVersion) || !writeU32(model_count)) {
    error_ = "cannot write solution header";
  }
}

bool SolutionWriter::good() const { return static_cast<bool>(stream_); }
const std::string& SolutionWriter::error() const { return error_; }

bool SolutionWriter::writeExact(const void* source, std::size_t bytes) {
  stream_.write(static_cast<const char*>(source), static_cast<std::streamsize>(bytes));
  if (!stream_) {
    error_ = "failed writing solution file";
    return false;
  }
  return true;
}

bool SolutionWriter::writeU32(std::uint32_t value) {
  char bytes[4];
  putU32Little(bytes, value);
  return writeExact(bytes, sizeof(bytes));
}

bool SolutionWriter::writeI32(std::int32_t value) {
  return writeU32(static_cast<std::uint32_t>(value));
}

bool SolutionWriter::writeF64(double value) {
  char bytes[8];
  putF64Little(bytes, value);
  return writeExact(bytes, sizeof(bytes));
}

std::uint64_t SolutionWriter::writeRecordMeta(
    std::uint32_t input_index, const std::string& model_id,
    std::uint32_t node_count, const SolveResult& result) {
  const std::uint64_t offset = static_cast<std::uint64_t>(stream_.tellp());
  const std::uint32_t id_length = static_cast<std::uint32_t>(model_id.size());
  if (!writeU32(input_index) || !writeU32(id_length) ||
      !writeU32(node_count) ||
      !writeI32(static_cast<std::int32_t>(result.status)) ||
      !writeF64(result.relative_residual)) {
    return 0;
  }
  if (id_length != 0 && !writeExact(model_id.data(), id_length)) return 0;
  if (isSolvable(result.status)) {
    if (result.solution.size() != node_count) {
      error_ = "solution vector length mismatch";
      return 0;
    }
    if (!writeExact(result.solution.data(),
                    result.solution.size() * sizeof(double))) {
      return 0;
    }
  }
  return offset;
}

std::uint64_t SolutionWriter::writeRecord(std::uint32_t input_index,
                                         const ModelInput& model,
                                         const SolveResult& result) {
  return writeRecordMeta(input_index, model.model_id, model.node_count, result);
}

bool SolutionWriter::close() {
  stream_.close();
  return static_cast<bool>(stream_);
}

std::string jsonEscape(const std::string& value) {
  std::string escaped;
  escaped.reserve(value.size() + 16);
  for (unsigned char ch : value) {
    switch (ch) {
      case '"': escaped += "\\\""; break;
      case '\\': escaped += "\\\\"; break;
      case '\b': escaped += "\\b"; break;
      case '\f': escaped += "\\f"; break;
      case '\n': escaped += "\\n"; break;
      case '\r': escaped += "\\r"; break;
      case '\t': escaped += "\\t"; break;
      default:
        if (ch < 0x20) {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
          escaped += buffer;
        } else {
          escaped.push_back(static_cast<char>(ch));
        }
    }
  }
  return escaped;
}

std::string statusJson(SolveStatus status) {
  return "\"" + std::string(statusName(status)) + "\"";
}

}  // namespace blade
