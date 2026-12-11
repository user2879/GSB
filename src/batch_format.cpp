#include "mycology/engine.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace mycology {
namespace {

constexpr char kFileMagic[8] = {'M', 'Y', 'C', 'O', 'B', 'A', 'T', '1'};
constexpr std::uint32_t kRecordMagic = 0x3143524Du;  // bytes: M R C 1
constexpr std::uint16_t kFormatVersion = 1;
constexpr std::uint32_t kFileFlags = 0;

void store_u16(std::uint8_t* out, std::uint16_t value) noexcept {
  out[0] = static_cast<std::uint8_t>(value);
  out[1] = static_cast<std::uint8_t>(value >> 8);
}

void store_u32(std::uint8_t* out, std::uint32_t value) noexcept {
  out[0] = static_cast<std::uint8_t>(value);
  out[1] = static_cast<std::uint8_t>(value >> 8);
  out[2] = static_cast<std::uint8_t>(value >> 16);
  out[3] = static_cast<std::uint8_t>(value >> 24);
}

void store_u64(std::uint8_t* out, std::uint64_t value) noexcept {
  for (std::size_t i = 0; i < 8; ++i) {
    out[i] = static_cast<std::uint8_t>(value >> (8 * i));
  }
}

std::uint16_t load_u16(const std::uint8_t* in) noexcept {
  return static_cast<std::uint16_t>(in[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(in[1]) << 8);
}

std::uint32_t load_u32(const std::uint8_t* in) noexcept {
  return static_cast<std::uint32_t>(in[0]) |
         (static_cast<std::uint32_t>(in[1]) << 8) |
         (static_cast<std::uint32_t>(in[2]) << 16) |
         (static_cast<std::uint32_t>(in[3]) << 24);
}

std::uint64_t load_u64(const std::uint8_t* in) noexcept {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(in[i]) << (8 * i);
  }
  return value;
}

bool write_all(FILE* file, const void* data, std::size_t size) noexcept {
  const auto* bytes = static_cast<const std::uint8_t*>(data);
  while (size != 0) {
    const std::size_t written = std::fwrite(bytes, 1, size, file);
    if (written == 0) {
      return false;
    }
    bytes += written;
    size -= written;
  }
  return true;
}

std::string io_error(const char* operation, const std::string& path) {
  return std::string(operation) + " failed for '" + path + "': " + std::strerror(errno);
}

}  // namespace

ParseError::ParseError(std::uint64_t offset, const std::string& message)
    : std::runtime_error(message + " (stream offset " + std::to_string(offset) + ")"),
      offset_(offset) {}

struct BatchStreamDecoder::Impl {
  enum class State { FileHeader, RecordHeader, Payload };

  explicit Impl(DecoderOptions options_in) : options(options_in) {
    payload.reserve(512u * 1024u + 4096u);
    record_header.fill(0);
    file_header.fill(0);
  }

  DecoderOptions options;
  DecoderStats decoder_stats;
  StreamCallbacks callbacks;
  State state = State::FileHeader;
  std::array<std::uint8_t, kBatchFileHeaderBytes> file_header{};
  std::array<std::uint8_t, kBatchRecordHeaderBytes> record_header{};
  std::size_t header_filled = 0;
  std::vector<std::uint8_t> payload;
  std::uint64_t payload_remaining = 0;
  std::uint64_t record_start_offset = 0;
  bool file_header_seen = false;
  bool finished = false;

  struct ParsedRecordHeader {
    std::uint64_t sequence = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t region_count = 0;
    std::uint32_t min_samples = 0;
    Metric metric = Metric::Entropy;
    std::uint32_t threshold_ppm = 0;
    std::uint32_t gray_bytes = 0;
    std::uint32_t mask_bytes = 0;
    std::uint32_t flags = 0;
    std::uint16_t shed_length = 0;
    std::uint16_t batch_length = 0;
    std::uint16_t image_length = 0;
    std::uint64_t payload_bytes = 0;
  };

  [[noreturn]] void fail(const std::string& message) const {
    throw ParseError(record_start_offset, message);
  }

  void parse_file_header() {
    if (std::memcmp(file_header.data(), kFileMagic, sizeof(kFileMagic)) != 0) {
      fail("invalid MYCOBATCH file magic");
    }
    const std::uint32_t version = load_u32(file_header.data() + 8);
    const std::uint32_t header_size = load_u32(file_header.data() + 12);
    const std::uint64_t flags = load_u64(file_header.data() + 16);
    const std::uint64_t declared = load_u64(file_header.data() + 24);
    if (version != kFormatVersion) {
      fail("unsupported MYCOBATCH version " + std::to_string(version));
    }
    if (header_size != kBatchFileHeaderBytes) {
      fail("unsupported MYCOBATCH header size " + std::to_string(header_size));
    }
    if (flags != 0) {
      fail("unsupported MYCOBATCH flags " + std::to_string(flags));
    }
    decoder_stats.declared_records = declared;
    file_header_seen = true;
    state = State::RecordHeader;
    header_filled = 0;
    record_start_offset = decoder_stats.bytes_received;
  }

  ParsedRecordHeader parse_record_header() const {
    ParsedRecordHeader parsed;
    if (load_u32(record_header.data()) != kRecordMagic) {
      fail("invalid MYCOBATCH record magic");
    }
    if (load_u16(record_header.data() + 4) != kFormatVersion) {
      fail("unsupported MYCOBATCH record version");
    }
    if (load_u16(record_header.data() + 6) != kBatchRecordHeaderBytes) {
      fail("unsupported MYCOBATCH record header size");
    }
    parsed.payload_bytes = load_u64(record_header.data() + 8);
    parsed.sequence = load_u64(record_header.data() + 16);
    parsed.width = load_u32(record_header.data() + 24);
    parsed.height = load_u32(record_header.data() + 28);
    parsed.region_count = load_u32(record_header.data() + 32);
    parsed.min_samples = load_u32(record_header.data() + 36);
    const std::uint32_t metric = load_u32(record_header.data() + 40);
    parsed.threshold_ppm = load_u32(record_header.data() + 44);
    parsed.gray_bytes = load_u32(record_header.data() + 48);
    parsed.mask_bytes = load_u32(record_header.data() + 52);
    parsed.flags = load_u32(record_header.data() + 56);
    parsed.shed_length = load_u16(record_header.data() + 64);
    parsed.batch_length = load_u16(record_header.data() + 66);
    parsed.image_length = load_u16(record_header.data() + 68);

    if (metric > static_cast<std::uint32_t>(Metric::GrayRange)) {
      fail("invalid metric id in record header");
    }
    if (parsed.flags != 0) {
      fail("unsupported per-record flags");
    }
    if (parsed.payload_bytes > options.max_record_payload) {
      fail("record payload exceeds configured limit");
    }
    const std::uint64_t metadata = static_cast<std::uint64_t>(parsed.shed_length) +
                                   parsed.batch_length + parsed.image_length;
    const std::uint64_t expected_payload = metadata + parsed.gray_bytes + parsed.mask_bytes;
    if (expected_payload != parsed.payload_bytes) {
      fail("record header lengths do not sum to payload_bytes");
    }
    parsed.metric = static_cast<Metric>(metric);
    return parsed;
  }

  void dispatch_record(const std::uint8_t* payload_data) {
    const ParsedRecordHeader parsed = parse_record_header();
    const std::size_t shed_off = 0;
    const std::size_t batch_off = shed_off + parsed.shed_length;
    const std::size_t image_off = batch_off + parsed.batch_length;
    const std::size_t gray_off = image_off + parsed.image_length;
    const std::size_t mask_off = gray_off + parsed.gray_bytes;

    ImageInput image;
    image.shed_id = std::string_view(
        reinterpret_cast<const char*>(payload_data + shed_off), parsed.shed_length);
    image.batch_id = std::string_view(
        reinterpret_cast<const char*>(payload_data + batch_off), parsed.batch_length);
    image.image_id = std::string_view(
        reinterpret_cast<const char*>(payload_data + image_off), parsed.image_length);
    image.width = parsed.width;
    image.height = parsed.height;
    image.policy.region_count = parsed.region_count;
    image.policy.min_samples = parsed.min_samples;
    image.policy.threshold_ppm = parsed.threshold_ppm;
    image.policy.metric = parsed.metric;
    image.gray = std::string_view(
        reinterpret_cast<const char*>(payload_data + gray_off), parsed.gray_bytes);
    image.mask = std::string_view(
        reinterpret_cast<const char*>(payload_data + mask_off), parsed.mask_bytes);
    image.sequence = parsed.sequence;

    ++decoder_stats.records_decoded;
    if (callbacks.on_image) {
      callbacks.on_image(image);
    }
    payload.clear();
    payload_remaining = 0;
    state = State::RecordHeader;
    header_filled = 0;
  }

  void feed(const std::uint8_t* data, std::size_t size) {
    if (finished) {
      throw std::logic_error("feed() called after finish()");
    }
    if (size == 0) {
      return;
    }
    std::size_t position = 0;
    while (position < size) {
      if (state == State::FileHeader) {
        const std::size_t take = std::min(size - position,
                                          kBatchFileHeaderBytes - header_filled);
        std::memcpy(file_header.data() + header_filled, data + position, take);
        header_filled += take;
        position += take;
        decoder_stats.bytes_received += take;
        if (header_filled == kBatchFileHeaderBytes) {
          parse_file_header();
        }
        continue;
      }

      if (state == State::RecordHeader) {
        const std::size_t take = std::min(size - position,
                                          kBatchRecordHeaderBytes - header_filled);
        std::memcpy(record_header.data() + header_filled, data + position, take);
        header_filled += take;
        position += take;
        decoder_stats.bytes_received += take;
        if (header_filled == kBatchRecordHeaderBytes) {
          const ParsedRecordHeader parsed = parse_record_header();
          decoder_stats.largest_record_payload =
              std::max(decoder_stats.largest_record_payload, parsed.payload_bytes);
          if (parsed.payload_bytes <= static_cast<std::uint64_t>(size - position)) {
            const std::size_t direct_size = static_cast<std::size_t>(parsed.payload_bytes);
            dispatch_record(data + position);
            position += direct_size;
            decoder_stats.bytes_received += direct_size;
            record_start_offset = decoder_stats.bytes_received;
            continue;
          }
          payload.resize(static_cast<std::size_t>(parsed.payload_bytes));
          payload_remaining = parsed.payload_bytes;
          if (payload_remaining == 0) {
            dispatch_record(payload.data());
            record_start_offset = decoder_stats.bytes_received;
          } else {
            state = State::Payload;
          }
        }
        continue;
      }

      const std::size_t available = size - position;
      const std::size_t take = static_cast<std::size_t>(
          std::min<std::uint64_t>(available, payload_remaining));
      const std::size_t payload_offset =
          static_cast<std::size_t>(payload.size() - payload_remaining);
      std::memcpy(payload.data() + payload_offset, data + position, take);
      payload_remaining -= take;
      position += take;
      decoder_stats.bytes_received += take;
      if (payload_remaining == 0) {
        dispatch_record(payload.data());
        record_start_offset = decoder_stats.bytes_received;
      }
    }
  }

  void finish() {
    if (finished) {
      return;
    }
    finished = true;
    if (decoder_stats.bytes_received == 0 && options.allow_empty_stream) {
      decoder_stats.declared_records = 0;
      return;
    }
    if (state == State::FileHeader) {
      throw ParseError(0, "truncated MYCOBATCH file header");
    }
    if (state == State::RecordHeader && header_filled != 0) {
      throw ParseError(record_start_offset, "truncated MYCOBATCH record header");
    }
    if (state == State::Payload) {
      throw ParseError(record_start_offset, "truncated MYCOBATCH record payload");
    }
    if (!file_header_seen) {
      throw ParseError(0, "missing MYCOBATCH file header");
    }
    if (decoder_stats.declared_records != std::numeric_limits<std::uint64_t>::max() &&
        decoder_stats.declared_records != decoder_stats.records_decoded) {
      throw ParseError(decoder_stats.bytes_received,
                       "decoded record count does not match file header");
    }
  }

  void reset() {
    decoder_stats = DecoderStats{};
    payload.clear();
    state = State::FileHeader;
    header_filled = 0;
    payload_remaining = 0;
    record_start_offset = 0;
    file_header_seen = false;
    finished = false;
  }
};

BatchStreamDecoder::BatchStreamDecoder(DecoderOptions options) : impl_(new Impl(options)) {}
BatchStreamDecoder::~BatchStreamDecoder() { delete impl_; }

void BatchStreamDecoder::set_callbacks(StreamCallbacks callbacks) {
  impl_->callbacks = std::move(callbacks);
}

void BatchStreamDecoder::feed(const std::uint8_t* data, std::size_t size) {
  impl_->feed(data, size);
}

void BatchStreamDecoder::feed(std::string_view bytes) {
  impl_->feed(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
}

void BatchStreamDecoder::finish() { impl_->finish(); }
void BatchStreamDecoder::reset() { impl_->reset(); }
const DecoderStats& BatchStreamDecoder::stats() const noexcept {
  return impl_->decoder_stats;
}

struct BatchWriter::Impl {
  Impl(const std::string& path_in, std::uint64_t declared_in)
      : path(path_in), declared(declared_in) {
    file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
      throw std::runtime_error(io_error("open", path));
    }
    std::array<std::uint8_t, kBatchFileHeaderBytes> header{};
    std::memcpy(header.data(), kFileMagic, sizeof(kFileMagic));
    store_u32(header.data() + 8, kFormatVersion);
    store_u32(header.data() + 12, kBatchFileHeaderBytes);
    store_u64(header.data() + 16, kFileFlags);
    store_u64(header.data() + 24, declared);
    if (!write_all(file, header.data(), header.size())) {
      const std::string message = io_error("write", path);
      std::fclose(file);
      file = nullptr;
      throw std::runtime_error(message);
    }
  }

  ~Impl() {
    if (file != nullptr) {
      std::fclose(file);
    }
  }

  void append(const ImageInput& image) {
    if (file == nullptr) {
      throw std::logic_error("append() called after close()");
    }
    if (image.shed_id.size() > std::numeric_limits<std::uint16_t>::max() ||
        image.batch_id.size() > std::numeric_limits<std::uint16_t>::max() ||
        image.image_id.size() > std::numeric_limits<std::uint16_t>::max()) {
      throw std::invalid_argument("identifier exceeds 65535 bytes");
    }
    if (image.gray.size() > std::numeric_limits<std::uint32_t>::max() ||
        image.mask.size() > std::numeric_limits<std::uint32_t>::max()) {
      throw std::invalid_argument("pixel payload exceeds uint32 length limit");
    }

    const std::uint64_t payload_bytes =
        static_cast<std::uint64_t>(image.shed_id.size()) + image.batch_id.size() +
        image.image_id.size() + image.gray.size() + image.mask.size();
    std::array<std::uint8_t, kBatchRecordHeaderBytes> header{};
    store_u32(header.data(), kRecordMagic);
    store_u16(header.data() + 4, kFormatVersion);
    store_u16(header.data() + 6, kBatchRecordHeaderBytes);
    store_u64(header.data() + 8, payload_bytes);
    store_u64(header.data() + 16, image.sequence);
    store_u32(header.data() + 24, image.width);
    store_u32(header.data() + 28, image.height);
    store_u32(header.data() + 32, image.policy.region_count);
    store_u32(header.data() + 36, image.policy.min_samples);
    store_u32(header.data() + 40, static_cast<std::uint32_t>(image.policy.metric));
    store_u32(header.data() + 44, image.policy.threshold_ppm);
    store_u32(header.data() + 48, static_cast<std::uint32_t>(image.gray.size()));
    store_u32(header.data() + 52, static_cast<std::uint32_t>(image.mask.size()));
    store_u32(header.data() + 56, 0);
    store_u32(header.data() + 60, 0);
    store_u16(header.data() + 64, static_cast<std::uint16_t>(image.shed_id.size()));
    store_u16(header.data() + 66, static_cast<std::uint16_t>(image.batch_id.size()));
    store_u16(header.data() + 68, static_cast<std::uint16_t>(image.image_id.size()));
    store_u16(header.data() + 70, 0);
    store_u64(header.data() + 72, 0);

    if (!write_all(file, header.data(), header.size()) ||
        !write_all(file, image.shed_id.data(), image.shed_id.size()) ||
        !write_all(file, image.batch_id.data(), image.batch_id.size()) ||
        !write_all(file, image.image_id.data(), image.image_id.size()) ||
        !write_all(file, image.gray.data(), image.gray.size()) ||
        !write_all(file, image.mask.data(), image.mask.size())) {
      throw std::runtime_error(io_error("write", path));
    }
  }

  void close() {
    if (file == nullptr) {
      return;
    }
    const int flush_result = std::fflush(file);
    const int close_result = std::fclose(file);
    file = nullptr;
    if (flush_result != 0 || close_result != 0) {
      throw std::runtime_error(io_error("close", path));
    }
  }

  std::string path;
  std::uint64_t declared;
  FILE* file = nullptr;
};

BatchWriter::BatchWriter(const std::string& path, std::uint64_t declared_records)
    : impl_(new Impl(path, declared_records)) {}
BatchWriter::~BatchWriter() { delete impl_; }
void BatchWriter::append(const ImageInput& image) { impl_->append(image); }
void BatchWriter::close() { impl_->close(); }

}  // namespace mycology
