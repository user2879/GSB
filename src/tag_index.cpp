#include "gsb/tag_index.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string_view>
#include <system_error>
#include <vector>

#include "file_format.h"
#include "gsb/io.h"
#include "gsb/results.h"

namespace gsb {
namespace {

constexpr std::size_t kBucketCount = 256;
constexpr std::size_t kBucketBufferEntries = 4096;

std::uint64_t mix_tag(std::uint64_t value) {
    value += 0x9e3779b97f4a7c15ull;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
    return value ^ (value >> 31);
}

std::size_t bucket_for_tag(std::uint64_t tag) {
    return static_cast<std::size_t>(mix_tag(tag) & (kBucketCount - 1));
}

bool write_meta(const std::string& path, const TagIndexMeta& meta, std::string& error) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot write tag index metadata: " + path;
        return false;
    }
    out << "version=2\n";
    out << "mode=" << (meta.affine ? "affine" : "bucketed") << '\n';
    out << "empty=" << (meta.empty ? 1 : 0) << '\n';
    out << "count=" << meta.count << '\n';
    out << "base=" << meta.base_tag << '\n';
    out << "min=" << meta.min_tag << '\n';
    out << "max=" << meta.max_tag << '\n';
    out << "bucket_count=" << meta.bucket_offsets.size() << '\n';
    for (std::size_t bucket = 0; bucket < meta.bucket_offsets.size(); ++bucket) {
        out << "bucket=" << bucket << ',' << meta.bucket_offsets[bucket] << ','
            << meta.bucket_counts[bucket] << '\n';
    }
    if (!out) {
        error = "failed while writing tag index metadata";
        return false;
    }
    return true;
}

bool read_meta(const std::string& path, TagIndexMeta& meta, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "tag index metadata is missing: " + path;
        return false;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::size_t equal = line.find('=');
        if (equal == std::string::npos) {
            continue;
        }
        std::string key = line.substr(0, equal);
        std::string_view value(line.data() + equal + 1, line.size() - equal - 1);
        std::uint64_t number = 0;
        if (key == "mode") {
            meta.affine = value == "affine";
        } else if (key == "empty") {
            std::uint64_t parsed = 0;
            if (!parse_u64(value, parsed)) {
                error = "corrupt tag index metadata";
                return false;
            }
            meta.empty = parsed != 0;
        } else if (key == "count" || key == "base" || key == "min" || key == "max" ||
                   key == "bucket_count") {
            if (!parse_u64(value, number)) {
                error = "corrupt tag index metadata";
                return false;
            }
            if (key == "count") {
                meta.count = number;
            } else if (key == "base") {
                meta.base_tag = number;
            } else if (key == "min") {
                meta.min_tag = number;
            } else if (key == "max") {
                meta.max_tag = number;
            } else {
                meta.bucket_offsets.assign(static_cast<std::size_t>(number), 0);
                meta.bucket_counts.assign(static_cast<std::size_t>(number), 0);
            }
        } else if (key == "bucket") {
            unsigned long long bucket = 0;
            unsigned long long offset = 0;
            unsigned long long count = 0;
            if (std::sscanf(std::string(value).c_str(), "%llu,%llu,%llu", &bucket, &offset,
                            &count) != 3 ||
                bucket >= meta.bucket_offsets.size()) {
                error = "corrupt tag index bucket metadata";
                return false;
            }
            meta.bucket_offsets[bucket] = offset;
            meta.bucket_counts[bucket] = count;
        }
    }
    return true;
}

struct BucketWriters {
    explicit BucketWriters(const std::filesystem::path& directory) : paths(kBucketCount) {
        for (std::size_t bucket = 0; bucket < kBucketCount; ++bucket) {
            char name[64];
            std::snprintf(name, sizeof(name), "bucket_%03zu.bin", bucket);
            paths[bucket] = (directory / name).string();
            files[bucket].open(paths[bucket], std::ios::binary | std::ios::trunc);
            buffers[bucket].reserve(kBucketBufferEntries);
        }
    }

    bool ok() const {
        for (const auto& file : files) {
            if (!file) {
                return false;
            }
        }
        return true;
    }

    bool push(std::size_t bucket, const TagOrderDisk& entry) {
        buffers[bucket].push_back(entry);
        if (buffers[bucket].size() >= kBucketBufferEntries) {
            return flush(bucket);
        }
        return true;
    }

    bool flush(std::size_t bucket) {
        auto& buffer = buffers[bucket];
        if (buffer.empty()) {
            return static_cast<bool>(files[bucket]);
        }
        files[bucket].write(reinterpret_cast<const char*>(buffer.data()),
                            static_cast<std::streamsize>(buffer.size() * sizeof(TagOrderDisk)));
        buffer.clear();
        return static_cast<bool>(files[bucket]);
    }

    bool finish() {
        bool success = true;
        for (std::size_t bucket = 0; bucket < kBucketCount; ++bucket) {
            success = flush(bucket) && success;
            files[bucket].close();
            success = static_cast<bool>(files[bucket]) && success;
        }
        return success;
    }

    std::array<std::ofstream, kBucketCount> files;
    std::array<std::vector<TagOrderDisk>, kBucketCount> buffers;
    std::vector<std::string> paths;
};

}  // namespace

bool TagIndex::build(const std::string& records_path, std::uint64_t record_count,
                     const std::string& directory, std::string& error) {
    meta_ = TagIndexMeta{};
    meta_.count = record_count;
    meta_.empty = record_count == 0;
    index_path_ = (std::filesystem::path(directory) / kTagIndexName).string();
    const std::string meta_path = (std::filesystem::path(directory) / kTagIndexMetaName).string();
    index_stream_.close();

    if (record_count > std::numeric_limits<std::uint32_t>::max()) {
        error = "record count exceeds the 32-bit tag index order limit";
        return false;
    }
    if (record_count == 0) {
        std::ofstream empty(index_path_, std::ios::binary | std::ios::trunc);
        if (!empty) {
            error = "cannot create empty tag index";
            return false;
        }
        return write_meta(meta_path, meta_, error);
    }

    std::ifstream records(records_path, std::ios::binary);
    if (!records) {
        error = "cannot open record spool for tag indexing: " + records_path;
        return false;
    }

    SpoolRecord record;
    if (!records.read(reinterpret_cast<char*>(&record), sizeof(record))) {
        error = "record spool is shorter than its declared count";
        return false;
    }
    meta_.base_tag = record.tag;
    meta_.min_tag = record.tag;
    meta_.max_tag = record.tag;
    bool affine = true;
    for (std::uint64_t i = 1; i < record_count; ++i) {
        if (!records.read(reinterpret_cast<char*>(&record), sizeof(record))) {
            error = "record spool is shorter than its declared count";
            return false;
        }
        if (affine && record.tag != meta_.base_tag + i) {
            affine = false;
        }
        meta_.min_tag = std::min(meta_.min_tag, record.tag);
        meta_.max_tag = std::max(meta_.max_tag, record.tag);
    }

    meta_.affine = affine;
    if (affine) {
        std::ofstream empty(index_path_, std::ios::binary | std::ios::trunc);
        if (!empty) {
            error = "cannot create affine tag index";
            return false;
        }
        return write_meta(meta_path, meta_, error);
    }

    const std::filesystem::path bucket_dir = std::filesystem::path(directory) / kTagChunksDirectory;
    std::error_code ec;
    std::filesystem::remove_all(bucket_dir, ec);
    std::filesystem::create_directories(bucket_dir, ec);
    if (ec) {
        error = "cannot create tag index bucket directory";
        return false;
    }

    BucketWriters writers(bucket_dir);
    if (!writers.ok()) {
        error = "cannot open tag index bucket writer";
        return false;
    }
    records.clear();
    records.seekg(0, std::ios::beg);
    for (std::uint64_t i = 0; i < record_count; ++i) {
        if (!records.read(reinterpret_cast<char*>(&record), sizeof(record))) {
            error = "record spool changed while distributing tags";
            return false;
        }
        TagOrderDisk entry;
        entry.tag = record.tag;
        entry.order = static_cast<std::uint32_t>(i + 1);
        if (!writers.push(bucket_for_tag(record.tag), entry)) {
            error = "failed to write a tag index bucket";
            return false;
        }
    }
    if (!writers.finish()) {
        error = "failed to finish tag index buckets";
        return false;
    }

    std::ofstream index_out(index_path_, std::ios::binary | std::ios::trunc);
    if (!index_out) {
        error = "cannot create bucketed tag index";
        return false;
    }
    meta_.bucket_offsets.assign(kBucketCount, 0);
    meta_.bucket_counts.assign(kBucketCount, 0);
    std::uint64_t emitted = 0;
    for (std::size_t bucket = 0; bucket < kBucketCount; ++bucket) {
        std::uintmax_t file_bytes = std::filesystem::file_size(writers.paths[bucket], ec);
        if (ec || file_bytes % sizeof(TagOrderDisk) != 0) {
            error = "corrupt tag index bucket file";
            return false;
        }
        std::size_t count = static_cast<std::size_t>(file_bytes / sizeof(TagOrderDisk));
        std::vector<TagOrderDisk> entries(count);
        if (count != 0) {
            std::ifstream bucket_in(writers.paths[bucket], std::ios::binary);
            if (!bucket_in.read(reinterpret_cast<char*>(entries.data()),
                                static_cast<std::streamsize>(file_bytes))) {
                error = "cannot read a tag index bucket";
                return false;
            }
        }
        std::sort(entries.begin(), entries.end(), [](const TagOrderDisk& lhs, const TagOrderDisk& rhs) {
            if (lhs.tag != rhs.tag) {
                return lhs.tag < rhs.tag;
            }
            return lhs.order < rhs.order;
        });
        for (std::size_t i = 1; i < entries.size(); ++i) {
            if (entries[i].tag == entries[i - 1].tag) {
                error = "duplicate instruction tag in batch: " + format_u64(entries[i].tag);
                std::filesystem::remove_all(bucket_dir, ec);
                return false;
            }
        }
        meta_.bucket_offsets[bucket] = emitted;
        meta_.bucket_counts[bucket] = count;
        emitted += count;
        if (count != 0) {
            index_out.write(reinterpret_cast<const char*>(entries.data()),
                            static_cast<std::streamsize>(file_bytes));
            if (!index_out) {
                error = "failed to write bucketed tag index";
                return false;
            }
        }
    }
    index_out.close();
    if (!index_out || emitted != record_count) {
        error = "failed to finish bucketed tag index";
        return false;
    }
    std::filesystem::remove_all(bucket_dir, ec);
    return write_meta(meta_path, meta_, error);
}

bool TagIndex::load(const std::string& directory, std::string& error) {
    meta_ = TagIndexMeta{};
    index_path_ = (std::filesystem::path(directory) / kTagIndexName).string();
    const std::string meta_path = (std::filesystem::path(directory) / kTagIndexMetaName).string();
    if (!read_meta(meta_path, meta_, error)) {
        return false;
    }
    index_stream_.close();
    if (!meta_.affine && !meta_.empty) {
        index_stream_.open(index_path_, std::ios::binary);
        if (!index_stream_) {
            error = "tag index file is missing";
            return false;
        }
    }
    return true;
}

bool TagIndex::lookup(std::uint64_t tag, std::uint64_t& order) const {
    if (meta_.empty) {
        return false;
    }
    if (meta_.affine) {
        if (tag < meta_.base_tag || tag - meta_.base_tag >= meta_.count) {
            return false;
        }
        order = tag - meta_.base_tag + 1;
        return true;
    }
    if (!index_stream_ || meta_.count == 0) {
        return false;
    }

    std::uint64_t low = 0;
    std::uint64_t high = meta_.count;
    if (!meta_.bucket_offsets.empty()) {
        std::size_t bucket = bucket_for_tag(tag);
        low = meta_.bucket_offsets[bucket];
        high = low + meta_.bucket_counts[bucket];
    }
    while (low < high) {
        std::uint64_t middle = low + (high - low) / 2;
        TagOrderDisk entry;
        index_stream_.clear();
        index_stream_.seekg(static_cast<std::streamoff>(middle * sizeof(TagOrderDisk)),
                            std::ios::beg);
        if (!index_stream_.read(reinterpret_cast<char*>(&entry), sizeof(entry))) {
            return false;
        }
        if (entry.tag < tag) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    if (low >= meta_.count) {
        return false;
    }
    TagOrderDisk entry;
    index_stream_.clear();
    index_stream_.seekg(static_cast<std::streamoff>(low * sizeof(TagOrderDisk)), std::ios::beg);
    if (!index_stream_.read(reinterpret_cast<char*>(&entry), sizeof(entry)) || entry.tag != tag) {
        return false;
    }
    order = entry.order;
    return true;
}

}  // namespace gsb
