#pragma once
#include <cstdio>
#include <cstring>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace delivery {

// A small append-only byte buffer with an anonymous temporary-file overflow.
// Records larger than the in-memory allowance therefore do not make peak RSS
// proportional to the largest record or to the number of rotation files.
class Spool {
public:
    explicit Spool(size_t memoryLimit = 4u * 1024u * 1024u)
        : memoryLimit_(memoryLimit) {}
    Spool(const Spool&) = delete;
    Spool& operator=(const Spool&) = delete;
    Spool(Spool&& other) noexcept { moveFrom(other); }
    Spool& operator=(Spool&& other) noexcept {
        if (this != &other) {
            clear();
            moveFrom(other);
        }
        return *this;
    }
    ~Spool() { clear(); }

    void append(std::string_view s) { append(s.data(), s.size()); }

    void append(const char* data, size_t n) {
        if (n == 0) return;
        if (n > SIZE_MAX - size_) throw std::length_error("spool too large");
        if (!file_ && mem_.size() + n <= memoryLimit_) {
            mem_.append(data, n);
            size_ += n;
            return;
        }
        ensureFile();
        if (std::fwrite(data, 1, n, file_) != n) {
            throw std::runtime_error("temporary spool write failed");
        }
        size_ += n;
    }

    void put(char c) { append(&c, 1); }

    uint64_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    bool spilled() const { return file_ != nullptr; }

    template <typename Sink>
    void replay(Sink&& sink) {
        if (!file_) {
            sink(std::string_view(mem_.data(), mem_.size()));
            return;
        }
        if (std::fflush(file_) != 0 || std::fseek(file_, 0, SEEK_SET) != 0) {
            throw std::runtime_error("temporary spool rewind failed");
        }
        char buf[256u * 1024u];
        size_t got;
        while ((got = std::fread(buf, 1, sizeof(buf), file_)) != 0) {
            sink(std::string_view(buf, got));
        }
        if (std::ferror(file_)) {
            throw std::runtime_error("temporary spool read failed");
        }
        std::clearerr(file_);
    }

    void clear() {
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
        }
        std::string().swap(mem_);
        size_ = 0;
    }

private:
    void ensureFile() {
        if (file_) return;
        file_ = std::tmpfile();
        if (!file_) throw std::runtime_error("cannot create temporary spool");
        if (!mem_.empty()) {
            if (std::fwrite(mem_.data(), 1, mem_.size(), file_) != mem_.size()) {
                throw std::runtime_error("temporary spool write failed");
            }
            std::string().swap(mem_);
            mem_.clear();
        }
    }

    void moveFrom(Spool& other) {
        memoryLimit_ = other.memoryLimit_;
        mem_ = std::move(other.mem_);
        file_ = other.file_;
        size_ = other.size_;
        other.file_ = nullptr;
        other.size_ = 0;
        other.mem_.clear();
    }

    size_t memoryLimit_;
    std::string mem_;
    std::FILE* file_ = nullptr;
    uint64_t size_ = 0;
};

} // namespace delivery
