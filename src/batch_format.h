#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "blade_solver.h"

namespace blade {

constexpr char kBatchMagic[8] = {'B', 'L', 'D', 'B', 'A', 'T', 'C', 'H'};
constexpr char kSolutionMagic[8] = {'B', 'L', 'D', 'S', 'O', 'L', '0', '1'};
constexpr std::uint32_t kFormatVersion = 1;
constexpr std::uint32_t kBatchHeaderSize = 32;
constexpr std::uint32_t kRecordHeaderSize = 40;
constexpr std::uint32_t kSolutionHeaderSize = 16;

struct BatchHeader {
  std::uint32_t version = kFormatVersion;
  std::uint32_t model_count = 0;
  std::uint32_t header_size = kBatchHeaderSize;
  std::uint32_t flags = 0;
};

// Location of one model record inside a BLDBATCH file, produced by scanning
// the 40-byte record headers.  All offsets are absolute byte offsets in the
// batch file.  The descriptor is immutable after the scan and safe to share
// between worker threads because loading uses pread() with an explicit offset.
struct RecordLocation {
  std::uint64_t header_offset = 0;
  std::uint64_t payload_offset = 0;
  std::uint32_t record_size = 0;
  std::uint32_t id_length = 0;
  std::uint32_t node_count = 0;
  std::uint16_t half_width = 0;
  std::uint8_t weight_kind = 0;
  std::uint8_t storage_layout = 0;
  double weighted_baseline = 0.0;
  std::uint32_t coefficient_count = 0;
  std::uint32_t weight_count = 0;
};

// Raw record as read from the file: the decoded header fields plus the bytes
// following the 40-byte record header (model id, node ids, coefficients, rhs,
// optional weights).  The payload is consumed by decodeRawRecord().
struct RawBatchRecord {
  std::uint32_t index = 0;
  std::uint32_t record_size = 0;
  std::uint32_t id_length = 0;
  std::uint32_t node_count = 0;
  std::uint16_t half_width = 0;
  std::uint8_t weight_kind = 0;
  std::uint8_t storage_layout = 0;
  double weighted_baseline = 0.0;
  std::uint32_t coefficient_count = 0;
  std::uint32_t weight_count = 0;
  std::vector<char> payload;
};

// Decode a raw record into an owning ModelInput.  Validates all counts.
bool decodeRawRecord(const RawBatchRecord& record, ModelInput& model,
                     std::string& error);

// Read the 32-byte batch header and scan all record headers with pread().
// The fd may be opened O_RDONLY and shared afterwards by concurrent loaders.
// Structural validation mirrors decodeRawRecord(); on success the scanned
// records are contiguous and exactly cover file_size bytes after the header.
bool scanBatchFile(int fd, BatchHeader& header,
                   std::vector<RecordLocation>& records,
                   std::string& error);

// Load one scanned record directly into a reusable ModelInput: each array is
// pread()'d straight into its destination vector, so no whole-record payload
// buffer or intermediate decode copy is needed.
bool loadModelRecord(int fd, const RecordLocation& record, ModelInput& model,
                     std::string& error);

// Encode the 16-byte BLDSOL01 file header.
std::string encodeSolutionHeader(std::uint32_t model_count);

// Encode one BLDSOL01 record exactly as SolutionWriter::writeRecordMeta does:
// index, id length, node count, status, residual, id bytes and (only for
// status == Solved) the little-endian double solution vector.
std::string encodeSolutionRecord(std::uint32_t input_index,
                                 const std::string& model_id,
                                 std::uint32_t node_count,
                                 const SolveResult& result);

// Exact-offset / full-count POSIX I/O helpers (regular files).
bool readAllFd(int fd, std::uint64_t offset, void* destination,
               std::size_t bytes, std::string& error);
bool writeAllFd(int fd, const void* source, std::size_t bytes,
                std::string& error);

class BatchReader {
 public:
  explicit BatchReader(const std::string& path);
  bool good() const;
  const std::string& error() const;
  const BatchHeader& header() const;
  bool readHeader();
  bool readModel(ModelInput& model);
  bool readRawRecord(RawBatchRecord& record);
  std::uint64_t tell();

 private:
  bool readExact(void* destination, std::size_t bytes);
  bool readU8(std::uint8_t& value);
  bool readU32(std::uint32_t& value);

  std::ifstream stream_;
  BatchHeader header_;
  std::string error_;
  std::vector<char> stream_buffer_;
};

class BatchWriter {
 public:
  explicit BatchWriter(const std::string& path);
  bool good() const;
  const std::string& error() const;
  bool writeHeader(std::uint32_t model_count);
  bool writeModel(const ModelInput& model);

 private:
  bool writeExact(const void* source, std::size_t bytes);
  bool writeU8(std::uint8_t value);
  bool writeU32(std::uint32_t value);
  bool writeU64(std::uint64_t value);
  bool writeF64(double value);

  std::ofstream stream_;
  std::string error_;
  std::vector<char> write_buffer_;
};

class SolutionWriter {
 public:
  explicit SolutionWriter(const std::string& path, std::uint32_t model_count);
  bool good() const;
  const std::string& error() const;
  std::uint64_t writeRecord(std::uint32_t input_index, const ModelInput& model,
                            const SolveResult& result);
  std::uint64_t writeRecordMeta(std::uint32_t input_index,
                               const std::string& model_id,
                               std::uint32_t node_count,
                               const SolveResult& result);
  bool close();

 private:
  bool writeExact(const void* source, std::size_t bytes);
  bool writeU32(std::uint32_t value);
  bool writeI32(std::int32_t value);
  bool writeF64(double value);

  std::ofstream stream_;
  std::string error_;
  std::vector<char> write_buffer_;
};

std::string jsonEscape(const std::string& value);
std::string statusJson(SolveStatus status);

}  // namespace blade
