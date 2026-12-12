#include "specfmt/engine.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>

#include <fcntl.h>
#include <sys/types.h>
#include <unistd.h>

namespace specfmt {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr std::size_t kMaxInputSlotBytes = 16u << 20;

class BufferedWriter {
 public:
  BufferedWriter() = default;
  ~BufferedWriter() { close(); }

  bool open(const fs::path& path, std::size_t capacity, std::string& error) {
    close();
    fd_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd_ < 0) {
      error = "cannot create " + path.string() + ": " + std::strerror(errno);
      return false;
    }
    buffer_.resize(capacity);
    used_ = 0;
    return true;
  }

  bool write(const void* data, std::size_t size, std::string& error) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    while (size != 0) {
      if (used_ == buffer_.size()) {
        if (!flush(error)) return false;
      }
      std::size_t take = std::min(size, buffer_.size() - used_);
      std::memcpy(buffer_.data() + used_, p, take);
      used_ += take;
      p += take;
      size -= take;
    }
    return true;
  }

  bool write_string(std::string_view text, std::string& error) {
    return write(text.data(), text.size(), error);
  }

  bool flush(std::string& error) {
    std::size_t offset = 0;
    while (offset < used_) {
      const ssize_t n = ::write(fd_, buffer_.data() + offset, used_ - offset);
      if (n < 0) {
        if (errno == EINTR) continue;
        error = std::string("write failed: ") + std::strerror(errno);
        return false;
      }
      offset += static_cast<std::size_t>(n);
    }
    written_ += used_;
    used_ = 0;
    return true;
  }

  std::uint64_t position() const { return written_ + used_; }

  bool write_at(std::uint64_t offset, const void* data, std::size_t size,
                std::string& error) {
    if (!flush(error)) return false;
    const auto* p = static_cast<const std::uint8_t*>(data);
    while (size != 0) {
      const ssize_t n = ::pwrite(fd_, p, size, static_cast<off_t>(offset));
      if (n < 0) {
        if (errno == EINTR) continue;
        error = std::string("pwrite failed: ") + std::strerror(errno);
        return false;
      }
      p += n;
      size -= static_cast<std::size_t>(n);
      offset += static_cast<std::uint64_t>(n);
    }
    return true;
  }

  bool close() {
    if (fd_ < 0) return true;
    std::string ignored;
    bool ok = flush(ignored);
    if (::close(fd_) != 0) ok = false;
    fd_ = -1;
    return ok;
  }

 private:
  int fd_ = -1;
  std::vector<std::uint8_t> buffer_;
  std::size_t used_ = 0;
  std::uint64_t written_ = 0;
};

class ChunkPipeline {
 public:
  struct Chunk {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::uint32_t batch = 0;
    std::size_t slot = 0;
  };

  ChunkPipeline(const std::vector<InputFile>& inputs, std::size_t chunk_size)
      : inputs_(inputs), chunk_size_(chunk_size), bytes_read_(inputs.size(), 0) {
    constexpr std::size_t kSlotCount = 3;
    buffers_.resize(kSlotCount);
    for (std::size_t i = 0; i < kSlotCount; ++i) {
      buffers_[i].resize(chunk_size_);
      free_slots_.push_back(kSlotCount - 1 - i);
    }
  }

  ~ChunkPipeline() { stop(); }

  bool start(std::string& error) {
    try {
      reader_ = std::thread(&ChunkPipeline::read_all, this);
      return true;
    } catch (const std::exception& ex) {
      error = std::string("cannot start input reader: ") + ex.what();
      return false;
    }
  }

  bool next(Chunk& chunk, std::string& error) {
    std::unique_lock<std::mutex> lock(mutex_);
    ready_cv_.wait(lock, [&] { return !ready_.empty() || done_; });
    if (ready_.empty()) {
      if (failed_) error = error_;
      return false;
    }
    const Ready ready = ready_.front();
    ready_.pop_front();
    chunk.data = buffers_[ready.slot].data();
    chunk.size = ready.size;
    chunk.batch = ready.batch;
    chunk.slot = ready.slot;
    return true;
  }

  void release(std::size_t slot) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      free_slots_.push_back(slot);
    }
    space_cv_.notify_one();
  }

  void stop() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_ = true;
    }
    space_cv_.notify_all();
    ready_cv_.notify_all();
    if (reader_.joinable()) reader_.join();
  }

  std::uint64_t bytes_read(std::size_t batch) const {
    return bytes_read_[batch];
  }

 private:
  struct Ready {
    std::size_t slot = 0;
    std::size_t size = 0;
    std::uint32_t batch = 0;
  };

  void fail(std::string message) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!failed_) {
        failed_ = true;
        error_ = std::move(message);
      }
      done_ = true;
    }
    ready_cv_.notify_all();
    space_cv_.notify_all();
  }

  void read_all() {
    try {
      for (std::size_t file_index = 0; file_index < inputs_.size(); ++file_index) {
        const InputFile& input = inputs_[file_index];
        const int fd = ::open(input.path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
          fail("cannot open " + input.path + ": " + std::strerror(errno));
          return;
        }
#if defined(POSIX_FADV_SEQUENTIAL)
        ::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
        std::uint64_t file_bytes = 0;
        for (;;) {
          std::size_t slot = 0;
          {
            std::unique_lock<std::mutex> lock(mutex_);
            space_cv_.wait(lock, [&] { return stop_ || !free_slots_.empty(); });
            if (stop_) {
              ::close(fd);
              return;
            }
            slot = free_slots_.back();
            free_slots_.pop_back();
          }

          ssize_t n = 0;
          do {
            n = ::read(fd, buffers_[slot].data(), chunk_size_);
          } while (n < 0 && errno == EINTR);
          if (n < 0) {
            {
              std::lock_guard<std::mutex> lock(mutex_);
              free_slots_.push_back(slot);
            }
            ::close(fd);
            fail("read failed for " + input.path + ": " + std::strerror(errno));
            return;
          }
          if (n == 0) {
            {
              std::lock_guard<std::mutex> lock(mutex_);
              free_slots_.push_back(slot);
            }
            space_cv_.notify_one();
            break;
          }

          file_bytes += static_cast<std::uint64_t>(n);
          {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stop_) {
              free_slots_.push_back(slot);
              ::close(fd);
              return;
            }
            ready_.push_back(
                Ready{slot, static_cast<std::size_t>(n),
                      static_cast<std::uint32_t>(file_index)});
          }
          ready_cv_.notify_one();
        }
        if (::close(fd) != 0) {
          fail("close failed for " + input.path);
          return;
        }
        bytes_read_[file_index] = file_bytes;
      }
      {
        std::lock_guard<std::mutex> lock(mutex_);
        done_ = true;
      }
      ready_cv_.notify_all();
    } catch (const std::exception& ex) {
      fail(std::string("input reader failed: ") + ex.what());
    }
  }

  const std::vector<InputFile>& inputs_;
  const std::size_t chunk_size_;
  std::vector<std::vector<std::uint8_t>> buffers_;
  std::vector<std::uint64_t> bytes_read_;

  std::mutex mutex_;
  std::condition_variable ready_cv_;
  std::condition_variable space_cv_;
  std::deque<std::size_t> free_slots_;
  std::deque<Ready> ready_;
  bool stop_ = false;
  bool done_ = false;
  bool failed_ = false;
  std::string error_;
  std::thread reader_;
};

std::uint32_t read_u32(const std::uint8_t* p, LengthEndian endian) {
  if (endian == LengthEndian::big) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
  }
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

std::string tsv_safe(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 4);
  for (char c : text) {
    if (c == '\t' || c == '\n' || c == '\r') {
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

void put_le32(std::uint8_t* p, std::uint32_t value) {
  p[0] = static_cast<std::uint8_t>(value);
  p[1] = static_cast<std::uint8_t>(value >> 8);
  p[2] = static_cast<std::uint8_t>(value >> 16);
  p[3] = static_cast<std::uint8_t>(value >> 24);
}

void put_le64(std::uint8_t* p, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    p[i] = static_cast<std::uint8_t>(value >> (8 * i));
  }
}

bool map_field_tag(std::uint8_t tag, TagMode mode, std::uint8_t& id) {
  if (tag >= 1 && tag <= 4) {
    id = tag;
    return true;
  }
  if (mode == TagMode::ascii) {
    switch (tag) {
      case 'S':
      case 's':
        id = 1;
        return true;
      case 'L':
      case 'l':
        id = 2;
        return true;
      case 'N':
      case 'n':
        id = 3;
        return true;
      case 'C':
      case 'c':
        id = 4;
        return true;
      default:
        return false;
    }
  }
  return false;
}

void add_category_sample(BatchStats& batch, Category category,
                         std::uint32_t record_in_batch,
                         std::uint32_t global_record, std::uint8_t field_id,
                         std::uint32_t field_offset) {
  const int index = static_cast<int>(category);
  if (index <= 0 || index >= kCategoryCount) return;
  std::uint8_t& count = batch.sample_count[index];
  if (count >= batch.samples[index].size()) return;
  CategorySample& sample = batch.samples[index][count++];
  sample.present = true;
  sample.record_in_batch = record_in_batch;
  sample.global_record = global_record;
  sample.field_id = field_id;
  sample.field_offset = field_offset;
}

class FrameParser {
 public:
  FrameParser(std::vector<BatchStats>& batches, const EngineOptions& options,
              BufferedWriter& records, BufferedWriter* rejects,
              BufferedWriter* record_index)
      : batches_(batches),
        options_(options),
        records_(records),
        rejects_(rejects),
        record_index_(record_index) {
    pending_.fields[0].boundary = Boundary::missing;
    pending_.fields[1].boundary = Boundary::missing;
    pending_.fields[2].boundary = Boundary::missing;
    pending_.fields[3].boundary = Boundary::missing;
  }

  bool feed(const std::uint8_t* data, std::size_t size,
            std::uint32_t source_batch, std::string& error) {
    std::size_t offset = 0;
    while (offset < size) {
      if (body_remaining_ != 0) {
        const std::size_t take = std::min<std::size_t>(body_remaining_, size - offset);
        capture_prefix(data + offset, take);
        validator_.feed(data + offset, take);
        body_position_ += static_cast<std::uint32_t>(take);
        body_remaining_ -= static_cast<std::uint32_t>(take);
        offset += take;
        if (body_remaining_ == 0 && !complete_current_field(error)) return false;
        continue;
      }

      if (head_fill_ < sizeof(head_)) {
        if (head_fill_ == 0) {
          head_batch_ = source_batch;
        }
        const std::size_t take =
            std::min<std::size_t>(sizeof(head_) - head_fill_, size - offset);
        std::memcpy(head_ + head_fill_, data + offset, take);
        head_fill_ += static_cast<std::uint32_t>(take);
        offset += take;
        if (head_fill_ == sizeof(head_) && !parse_frame_header(error)) return false;
        continue;
      }

      error = "internal parser state error";
      return false;
    }
    return true;
  }

  bool finish(std::string& error) {
    if (pending_active_ && current_field_active_) {
      FieldResult partial;
      partial.verdict = Verdict::unfinished;
      partial.boundary = Boundary::partial;
      partial.length = body_position_;
      pending_.fields[field_slot_] = partial;
      if (field_batch_ < batches_.size()) {
        ++batches_[field_batch_].partial_fields;
      }
    }

    if (pending_active_) {
      finalize_record(RecordStatus::unfinished_tail, error);
      if (!error.empty()) return false;
    } else if (head_fill_ != 0) {
      if (!begin_record(head_batch_, error)) return false;
      if (!finalize_record(RecordStatus::unfinished_tail, error)) return false;
    }
    return true;
  }

  std::uint64_t records_written() const { return records_written_; }
  std::uint64_t index_entries() const { return index_entries_; }

 private:
  bool parse_frame_header(std::string& error) {
    const std::uint32_t declared = read_u32(head_, options_.length_endian);
    std::uint32_t body_length = 0;
    if (options_.length_mode == LengthMode::total) {
      if (declared < 5) {
        error = "frame length " + std::to_string(declared) + " is smaller than 5";
        return false;
      }
      body_length = declared - 5;
    } else {
      body_length = declared;
    }
    if (body_length > options_.max_frame_bytes) {
      error = "field body of " + std::to_string(body_length) +
              " bytes exceeds --max-frame-bytes";
      return false;
    }

    std::uint8_t id = 0;
    if (!map_field_tag(head_[4], options_.tag_mode, id)) {
      std::ostringstream oss;
      oss << "unknown field tag 0x" << std::hex << std::setw(2)
          << std::setfill('0') << static_cast<unsigned>(head_[4]);
      error = oss.str();
      return false;
    }
    if (!begin_record(head_batch_, error)) return false;
    if (pending_.fields[field_index(static_cast<FieldId>(id))].verdict !=
        Verdict::unfinished) {
      error = "duplicate field tag in one four-field record";
      return false;
    }

    field_id_ = id;
    field_slot_ = field_index(static_cast<FieldId>(id));
    field_batch_ = head_batch_;
    current_field_active_ = true;
    body_length_ = body_length;
    body_position_ = 0;
    body_remaining_ = body_length;
    prefix_length_ = 0;
    validator_.reset();
    head_fill_ = 0;

    if (body_remaining_ == 0) {
      return complete_current_field(error);
    }
    return true;
  }

  void capture_prefix(const std::uint8_t* data, std::size_t size) {
    if (prefix_length_ >= sizeof(prefix_)) return;
    const std::size_t take =
        std::min<std::size_t>(sizeof(prefix_) - prefix_length_, size);
    std::memcpy(prefix_ + prefix_length_, data, take);
    prefix_length_ += static_cast<std::uint32_t>(take);
  }

  bool complete_current_field(std::string& error) {
    validator_.finish();
    FieldResult result;
    result.flags = 0;
    result.length = body_length_;
    if (body_length_ == 0) {
      result.verdict = Verdict::valid;
      result.boundary = Boundary::empty;
      result.category = static_cast<std::uint8_t>(Category::none);
      result.offset = 0;
    } else if (body_length_ == 1) {
      result.verdict = validator_.valid() ? Verdict::valid : Verdict::invalid;
      result.boundary = Boundary::single_byte;
      result.category = static_cast<std::uint8_t>(validator_.category());
      result.offset = validator_.error_offset();
    } else {
      result.verdict = validator_.valid() ? Verdict::valid : Verdict::invalid;
      result.boundary =
          (prefix_length_ >= 3 && prefix_[0] == 0xef && prefix_[1] == 0xbb &&
           prefix_[2] == 0xbf)
              ? Boundary::bom_prefixed
              : Boundary::normal;
      result.category = static_cast<std::uint8_t>(validator_.category());
      result.offset = validator_.error_offset();
    }

    pending_.fields[field_slot_] = result;
    pending_.missing_mask &=
        static_cast<std::uint8_t>(~(1u << field_slot_));
    ++pending_.complete_fields;
    current_field_active_ = false;

    if (field_batch_ >= batches_.size()) {
      error = "internal batch index error";
      return false;
    }
    BatchStats& stats = batches_[field_batch_];
    ++stats.complete_fields;
    if (result.verdict == Verdict::valid) {
      ++stats.valid_fields;
    } else {
      ++stats.invalid_fields;
      const Category category = static_cast<Category>(result.category);
      ++stats.category_counts[static_cast<int>(category)];
      add_category_sample(stats, category, pending_.record_in_batch,
                          pending_.global_index, field_id_, result.offset);
      if (rejects_ != nullptr) {
        std::ostringstream line;
        line << stats.id << '\t' << tsv_safe(stats.name) << '\t'
             << (pending_.record_in_batch + 1) << '\t'
             << (pending_.global_index + 1) << '\t'
             << static_cast<unsigned>(field_id_) << '\t'
             << field_id_name(field_id_) << '\t'
             << category_name(category) << '\t' << category_name_zh(category)
             << '\t' << result.offset << '\t' << result.length << '\n';
        if (!rejects_->write_string(line.str(), error)) return false;
      }
    }

    switch (result.boundary) {
      case Boundary::empty:
        ++stats.empty_fields;
        break;
      case Boundary::single_byte:
        ++stats.single_byte_fields;
        break;
      case Boundary::bom_prefixed:
        ++stats.bom_prefixed_fields;
        break;
      default:
        break;
    }

    if (pending_.complete_fields == kFieldCount) {
      return finalize_record(RecordStatus::complete, error);
    }
    return true;
  }

  bool begin_record(std::uint32_t batch_id, std::string& error) {
    if (pending_active_) return true;
    if (batch_id >= batches_.size()) {
      error = "internal batch index error";
      return false;
    }
    if (next_global_ == std::numeric_limits<std::uint32_t>::max()) {
      error = "record count exceeds compact result index capacity";
      return false;
    }
    BatchStats& batch = batches_[batch_id];
    pending_ = RecordResult{};
    pending_.global_index = next_global_++;
    pending_.batch_id = batch_id;
    pending_.record_in_batch = static_cast<std::uint32_t>(batch.records);
    pending_.status = RecordStatus::complete;
    pending_.missing_mask = 0x0f;
    pending_.complete_fields = 0;
    pending_.fields[0].boundary = Boundary::missing;
    pending_.fields[1].boundary = Boundary::missing;
    pending_.fields[2].boundary = Boundary::missing;
    pending_.fields[3].boundary = Boundary::missing;
    if (batch.records == 0) {
      batch.first_global = next_global_ - 1;
    }
    ++batch.records;
    pending_active_ = true;
    return true;
  }

  bool finalize_record(RecordStatus status, std::string& error) {
    if (!pending_active_) return true;
    pending_.status = status;
    if (status == RecordStatus::complete) {
      pending_.missing_mask = 0;
    }
    BatchStats& start_batch = batches_[pending_.batch_id];
    if (status == RecordStatus::complete) {
      ++start_batch.complete_records;
    } else {
      ++start_batch.unfinished_records;
      for (int i = 0; i < kFieldCount; ++i) {
        const FieldResult& field = pending_.fields[i];
        if (field.verdict == Verdict::unfinished) {
          if (field.boundary == Boundary::partial) {
            // Counted when the partial field was discovered.
          } else {
            ++start_batch.missing_fields;
          }
        }
      }
    }

    if (record_index_ != nullptr &&
        pending_.global_index % kRecordIndexInterval == 0) {
      std::uint8_t entry[kRecordIndexEntrySize];
      put_le64(entry, records_.position());
      put_le32(entry + 8, pending_.global_index);
      if (!record_index_->write(entry, sizeof(entry), error)) return false;
      ++index_entries_;
    }
    std::uint8_t row[kCompactRecordMaxBytes];
    const std::size_t row_size = encode_compact_record(pending_, row);
    if (!records_.write(row, row_size, error)) return false;
    ++records_written_;
    pending_active_ = false;
    current_field_active_ = false;
    body_remaining_ = 0;
    body_position_ = 0;
    body_length_ = 0;
    head_fill_ = 0;
    return true;
  }

  std::vector<BatchStats>& batches_;
  const EngineOptions& options_;
  BufferedWriter& records_;
  BufferedWriter* rejects_ = nullptr;
  BufferedWriter* record_index_ = nullptr;
  std::uint64_t index_entries_ = 0;

  std::uint8_t head_[5]{};
  std::uint32_t head_fill_ = 0;
  std::uint32_t head_batch_ = 0;

  std::uint8_t field_id_ = 0;
  int field_slot_ = 0;
  std::uint32_t field_batch_ = 0;
  bool current_field_active_ = false;
  std::uint32_t body_length_ = 0;
  std::uint32_t body_position_ = 0;
  std::uint32_t body_remaining_ = 0;
  std::uint8_t prefix_[3]{};
  std::uint32_t prefix_length_ = 0;
  Utf8Validator validator_;

  RecordResult pending_;
  bool pending_active_ = false;
  std::uint32_t next_global_ = 0;
  std::uint64_t records_written_ = 0;
};

bool write_text_file(const fs::path& path, const std::string& body,
                     std::string& error) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "cannot create " + path.string();
    return false;
  }
  out.write(body.data(), static_cast<std::streamsize>(body.size()));
  if (!out) {
    error = "cannot write " + path.string();
    return false;
  }
  return true;
}

std::string batch_header() {
  return "batch_id\tbatch_name\tpath\tbytes\tfirst_global_record_no\trecords\t"
         "complete_records\tunfinished_records\tcomplete_fields\tvalid_fields\t"
         "invalid_fields\tempty_fields\tsingle_byte_fields\tbom_prefixed_fields\t"
         "partial_fields\tmissing_fields\ttruncated\toverlong\tsurrogate\t"
         "orphan_continuation\tinvalid_continuation\tinvalid_lead\tout_of_range\n";
}

void append_batch_row(std::ostringstream& out, const BatchStats& batch) {
  out << batch.id << '\t' << tsv_safe(batch.name) << '\t'
      << tsv_safe(batch.path) << '\t' << batch.bytes << '\t'
      << (batch.records == 0 ? 0 : batch.first_global + 1) << '\t'
      << batch.records << '\t' << batch.complete_records << '\t'
      << batch.unfinished_records << '\t' << batch.complete_fields << '\t'
      << batch.valid_fields << '\t' << batch.invalid_fields << '\t'
      << batch.empty_fields << '\t' << batch.single_byte_fields << '\t'
      << batch.bom_prefixed_fields << '\t' << batch.partial_fields << '\t'
      << batch.missing_fields;
  for (int i = 1; i < kCategoryCount; ++i) {
    out << '\t' << batch.category_counts[i];
  }
  out << '\n';
}

std::string category_table(const std::vector<BatchStats>& batches) {
  std::ostringstream out;
  out << "batch_id\tbatch_name\tcategory\tcategory_zh\tcount";
  for (int i = 1; i <= 3; ++i) {
    out << "\tsample" << i << "_record_no\tsample" << i
        << "_field_id\tsample" << i << "_field_name\tsample" << i
        << "_field_offset";
  }
  out << '\n';
  for (const BatchStats& batch : batches) {
    for (int category = 1; category < kCategoryCount; ++category) {
      out << batch.id << '\t' << tsv_safe(batch.name) << '\t'
          << category_name(static_cast<Category>(category)) << '\t'
          << category_name_zh(static_cast<Category>(category)) << '\t'
          << batch.category_counts[category];
      for (int s = 0; s < 3; ++s) {
        if (s < batch.sample_count[category]) {
          const CategorySample& sample = batch.samples[category][s];
          out << '\t' << (sample.record_in_batch + 1) << '\t'
              << static_cast<unsigned>(sample.field_id) << '\t'
              << field_id_name(sample.field_id) << '\t'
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

void aggregate(const std::vector<BatchStats>& batches, RunSummary& summary) {
  for (const BatchStats& batch : batches) {
    summary.input_bytes += batch.bytes;
    summary.records += batch.records;
    summary.complete_records += batch.complete_records;
    summary.unfinished_records += batch.unfinished_records;
    summary.complete_fields += batch.complete_fields;
    summary.valid_fields += batch.valid_fields;
    summary.invalid_fields += batch.invalid_fields;
    summary.empty_fields += batch.empty_fields;
    summary.single_byte_fields += batch.single_byte_fields;
    summary.bom_prefixed_fields += batch.bom_prefixed_fields;
    summary.partial_fields += batch.partial_fields;
    summary.missing_fields += batch.missing_fields;
    for (int i = 0; i < kCategoryCount; ++i) {
      summary.category_counts[i] += batch.category_counts[i];
    }
  }
}

std::string summary_json(const RunSummary& summary,
                         const std::vector<BatchStats>& batches,
                         const EngineOptions& options) {
  std::ostringstream out;
  out << std::fixed << std::setprecision(6);
  out << "{\n";
  out << "  \"status\": \"ok\",\n";
  out << "  \"tool_version\": \"" << kToolVersion << "\",\n";
  out << "  \"wire_format\": \"" << kWireFormat << "\",\n";
  out << "  \"out_dir\": \"" << json_escape(summary.out_dir) << "\",\n";
  out << "  \"protocol\": {\"chunk_size\": " << options.chunk_size
      << ", \"length_endian\": \""
      << (options.length_endian == LengthEndian::big ? "big" : "little")
      << "\", \"length_mode\": \""
      << (options.length_mode == LengthMode::total ? "total" : "body")
      << "\", \"tag_mode\": \""
      << (options.tag_mode == TagMode::numeric ? "numeric" : "ascii")
      << "\", \"max_frame_bytes\": " << options.max_frame_bytes << "},\n";
  out << "  \"batch_count\": " << batches.size() << ",\n";
  out << "  \"input_bytes\": " << summary.input_bytes << ",\n";
  out << "  \"input_mib\": " << (static_cast<double>(summary.input_bytes) /
                                  (1024.0 * 1024.0))
      << ",\n";
  out << "  \"records\": " << summary.records << ",\n";
  out << "  \"complete_records\": " << summary.complete_records << ",\n";
  out << "  \"unfinished_records\": " << summary.unfinished_records << ",\n";
  out << "  \"complete_fields\": " << summary.complete_fields << ",\n";
  out << "  \"valid_fields\": " << summary.valid_fields << ",\n";
  out << "  \"invalid_fields\": " << summary.invalid_fields << ",\n";
  out << "  \"empty_fields\": " << summary.empty_fields << ",\n";
  out << "  \"single_byte_fields\": " << summary.single_byte_fields << ",\n";
  out << "  \"bom_prefixed_fields\": " << summary.bom_prefixed_fields << ",\n";
  out << "  \"partial_fields\": " << summary.partial_fields << ",\n";
  out << "  \"missing_fields\": " << summary.missing_fields << ",\n";
  out << "  \"category_counts\": {";
  for (int i = 1; i < kCategoryCount; ++i) {
    if (i != 1) out << ", ";
    out << '"' << category_name(static_cast<Category>(i)) << "\": "
        << summary.category_counts[i];
  }
  out << "},\n";
  out << "  \"category_sum_matches_invalid_fields\": "
      << (([&]() {
            std::uint64_t sum = 0;
            for (int i = 1; i < kCategoryCount; ++i) sum += summary.category_counts[i];
            return sum == summary.invalid_fields;
          }())
              ? "true"
              : "false")
      << ",\n";
  out << "  \"elapsed_seconds\": " << summary.elapsed_seconds << ",\n";
  out << "  \"throughput_mib_per_s\": " << summary.throughput_mib_s << ",\n";
  out << "  \"peak_rss_kib\": " << summary.peak_rss_kib << ",\n";
  out << "  \"peak_rss_mib\": "
      << (static_cast<double>(summary.peak_rss_kib) / 1024.0) << ",\n";
  out << "  \"result_index\": \"records.bin\",\n";
  out << "  \"result_record_encoding\": \"compact-v2\",\n";
  out << "  \"result_record_max_bytes\": " << kCompactRecordMaxBytes << ",\n";
  out << "  \"record_index\": \"record_index.bin\",\n";
  out << "  \"record_index_interval\": " << kRecordIndexInterval << ",\n";
  out << "  \"record_numbering\": \"1-based in public views\",\n";
  out << "  \"field_offset_unit\": \"byte, 0-based within field text\"\n";
  out << "}\n";
  return out.str();
}

bool same_path(const fs::path& a, const fs::path& b) {
  std::error_code ec;
  return fs::equivalent(a, b, ec) && !ec;
}

bool is_candidate_batch_file(const fs::directory_entry& entry) {
  if (!entry.is_regular_file()) return false;
  const std::string name = entry.path().filename().string();
  if (name.empty() || name[0] == '.') return false;
  std::string ext = entry.path().extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  static const std::array<const char*, 8> preferred = {
      ".spf", ".isv", ".bin", ".dat", ".raw", ".frames", ".utf8", ".txt"};
  for (const char* candidate : preferred) {
    if (ext == candidate) return !(ext == ".txt");
  }
  return false;
}

}  // namespace

bool discover_inputs(const std::vector<std::string>& paths,
                     std::vector<InputFile>& inputs, std::string& error) {
  inputs.clear();
  std::vector<fs::path> files;
  std::error_code ec;
  for (const std::string& raw : paths) {
    fs::path path(raw);
    if (!fs::exists(path, ec) || ec) {
      error = "input path does not exist: " + raw;
      return false;
    }
    if (fs::is_regular_file(path, ec)) {
      files.push_back(path);
    } else if (fs::is_directory(path, ec)) {
      std::vector<fs::path> local;
      for (const auto& entry : fs::directory_iterator(path, ec)) {
        if (ec) break;
        if (is_candidate_batch_file(entry)) local.push_back(entry.path());
      }
      if (ec) {
        error = "cannot scan directory " + raw + ": " + ec.message();
        return false;
      }
      if (local.empty()) {
        for (const auto& entry : fs::directory_iterator(path, ec)) {
          if (ec) break;
          if (!entry.is_regular_file()) continue;
          const std::string name = entry.path().filename().string();
          if (!name.empty() && name[0] == '.') continue;
          std::string ext = entry.path().extension().string();
          std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
          });
          if (ext == ".json" || ext == ".tsv" || ext == ".csv" || ext == ".md") {
            continue;
          }
          local.push_back(entry.path());
        }
      }
      std::sort(local.begin(), local.end());
      files.insert(files.end(), local.begin(), local.end());
    } else {
      error = "input is neither a regular file nor a directory: " + raw;
      return false;
    }
  }

  if (files.empty()) {
    error = "no input batch files found";
    return false;
  }

  std::vector<std::string> seen_names;
  std::vector<fs::path> seen_paths;
  for (const fs::path& path : files) {
    bool duplicate = false;
    for (const fs::path& prior : seen_paths) {
      if (same_path(path, prior)) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) continue;
    InputFile input;
    input.path = path.string();
    input.batch_name = path.filename().string();
    const std::uintmax_t size = fs::file_size(path, ec);
    if (ec) {
      error = "cannot stat " + path.string() + ": " + ec.message();
      return false;
    }
    input.bytes = static_cast<std::uint64_t>(size);
    if (std::find(seen_names.begin(), seen_names.end(), input.batch_name) !=
        seen_names.end()) {
      error = "duplicate batch filename: " + input.batch_name +
              "; use distinct filenames so query names remain unambiguous";
      return false;
    }
    seen_names.push_back(input.batch_name);
    seen_paths.push_back(path);
    inputs.push_back(std::move(input));
  }
  return true;
}

std::uint64_t peak_rss_kib() {
  std::ifstream status("/proc/self/status");
  std::string key;
  while (status >> key) {
    if (key == "VmHWM:") {
      std::uint64_t value = 0;
      status >> value;
      return value;
    }
    std::string rest;
    std::getline(status, rest);
  }
  return 0;
}

bool run_validation(const std::vector<InputFile>& inputs,
                    const std::string& out_dir, const EngineOptions& options,
                    RunSummary& summary, std::string& error) {
  error.clear();
  const auto start = Clock::now();
  const fs::path out_path(out_dir);
  std::error_code ec;
  fs::create_directories(out_path, ec);
  if (ec) {
    error = "cannot create output directory " + out_dir + ": " + ec.message();
    return false;
  }
  summary = RunSummary{};
  summary.out_dir = out_dir;

  std::vector<BatchStats> batches;
  batches.reserve(inputs.size());
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    BatchStats stats;
    stats.id = static_cast<std::uint32_t>(i);
    stats.name = inputs[i].batch_name;
    stats.path = inputs[i].path;
    stats.bytes = inputs[i].bytes;
    batches.push_back(std::move(stats));
  }

  BufferedWriter records;
  if (!records.open(out_path / "records.bin", 2u << 20, error)) return false;
  std::uint8_t placeholder[kResultHeaderSize]{};
  if (!records.write(placeholder, sizeof(placeholder), error)) return false;

  BufferedWriter record_index;
  if (!record_index.open(out_path / "record_index.bin", 256u << 10, error)) {
    return false;
  }
  if (!record_index.write(placeholder, sizeof(placeholder), error)) return false;

  BufferedWriter rejects;
  if (options.write_rejects) {
    if (!rejects.open(out_path / "rejects.tsv", 1u << 20, error)) return false;
    const std::string header =
        "batch_id\tbatch_name\trecord_no\tglobal_record_no\tfield_id\t"
        "field_name\tcategory\tcategory_zh\tfield_offset\tfield_length\n";
    if (!rejects.write_string(header, error)) return false;
  }

  FrameParser parser(batches, options, records,
                     options.write_rejects ? &rejects : nullptr, &record_index);
  if (options.chunk_size == 0) {
    error = "--chunk-size must be greater than zero";
    return false;
  }

  const std::size_t feed_chunk_size =
      std::min(options.chunk_size, kMaxInputSlotBytes);
  ChunkPipeline pipeline(inputs, feed_chunk_size);
  if (!pipeline.start(error)) return false;
  ChunkPipeline::Chunk chunk;
  while (pipeline.next(chunk, error)) {
    if (!parser.feed(chunk.data, chunk.size, chunk.batch, error)) {
      pipeline.stop();
      return false;
    }
    pipeline.release(chunk.slot);
  }
  pipeline.stop();
  if (!error.empty()) return false;

  for (std::size_t file_index = 0; file_index < inputs.size(); ++file_index) {
    const std::uint64_t file_bytes = pipeline.bytes_read(file_index);
    batches[file_index].bytes = file_bytes;
    summary.input_bytes += file_bytes;
  }

  if (!parser.finish(error)) return false;
  if (!records.flush(error)) return false;

  std::uint8_t header[kResultHeaderSize];
  encode_result_header(header, parser.records_written(),
                       static_cast<std::uint32_t>(batches.size()));
  if (!records.write_at(0, header, sizeof(header), error)) return false;
  if (!records.close() && error.empty()) error = "failed to close records.bin";
  if (!error.empty()) return false;

  std::uint8_t index_header[kRecordIndexHeaderSize]{};
  std::memcpy(index_header, "SPFIDX01", 8);
  put_le32(index_header + 8, 1);
  put_le32(index_header + 12, kRecordIndexInterval);
  put_le64(index_header + 16, parser.index_entries());
  put_le32(index_header + 24,
           static_cast<std::uint32_t>(parser.records_written()));
  if (!record_index.write_at(0, index_header, sizeof(index_header), error)) {
    return false;
  }
  if (!record_index.close() && error.empty()) {
    error = "failed to close record_index.bin";
  }
  if (!error.empty()) return false;
  if (options.write_rejects) {
    if (!rejects.flush(error)) return false;
    if (!rejects.close() && error.empty()) error = "failed to close rejects.tsv";
    if (!error.empty()) return false;
  }

  std::ostringstream batch_text;
  batch_text << batch_header();
  for (const BatchStats& batch : batches) append_batch_row(batch_text, batch);
  if (!write_text_file(out_path / "batches.tsv", batch_text.str(), error)) {
    return false;
  }
  if (!write_text_file(out_path / "category_counts.tsv", category_table(batches),
                       error)) {
    return false;
  }

  summary.records = 0;
  summary.input_bytes = 0;
  aggregate(batches, summary);
  const auto end = Clock::now();
  summary.elapsed_seconds = std::chrono::duration<double>(end - start).count();
  summary.throughput_mib_s =
      summary.elapsed_seconds > 0
          ? (static_cast<double>(summary.input_bytes) / (1024.0 * 1024.0)) /
                summary.elapsed_seconds
          : 0.0;
  summary.peak_rss_kib = peak_rss_kib();
  if (!write_text_file(out_path / "summary.json",
                       summary_json(summary, batches, options), error)) {
    return false;
  }
  return true;
}

}  // namespace specfmt
