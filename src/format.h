#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

// 列式化验批次文件格式 (WSB1, little-endian):
//   FileHeader: magic[4]="WSB1", version u32, ncols u32, nrows u64
//   ColDesc[ncols]: name[16] ( NUL 填充 ), type u32, reserved u32
//   随后按列依次存放各列数据, 每列 nrows * type_size 字节。
// 必需列: point(u32) 采样点编码, ts(u32) 采样时刻, indicator(u32) 指标编码,
//         value(f64) 原始数值。
// 可选列: null(u8) 空值标志, trunc(u8) 截断标记, scale(f64) 单位换算系数。
// 其余列视为与统计无关, 读取时跳过。

namespace ws {

enum class ColType : uint32_t { U32 = 0, F64 = 1, U8 = 2 };

inline uint32_t col_type_size(ColType t) {
  switch (t) {
    case ColType::U32: return 4;
    case ColType::F64: return 8;
    case ColType::U8:  return 1;
  }
  throw std::runtime_error("unknown column type");
}

struct Column {
  std::string name;
  ColType type;
  const void* data;  // 指向 nrows 个元素的连续内存
};

class BatchWriter {
 public:
  BatchWriter(const std::string& path, const std::vector<Column>& cols,
              uint64_t nrows) {
    f_ = std::fopen(path.c_str(), "wb");
    if (!f_) throw std::runtime_error("cannot open for write: " + path);
    const char magic[4] = {'W', 'S', 'B', '1'};
    uint32_t version = 1;
    uint32_t ncols = static_cast<uint32_t>(cols.size());
    write_raw(magic, 4);
    write_raw(&version, 4);
    write_raw(&ncols, 4);
    write_raw(&nrows, 8);
    for (const auto& c : cols) {
      char name[16] = {0};
      if (c.name.size() >= sizeof(name))
        throw std::runtime_error("column name too long: " + c.name);
      std::memcpy(name, c.name.data(), c.name.size());
      uint32_t type = static_cast<uint32_t>(c.type);
      uint32_t reserved = 0;
      write_raw(name, sizeof(name));
      write_raw(&type, 4);
      write_raw(&reserved, 4);
    }
    for (const auto& c : cols) {
      uint64_t bytes = nrows * col_type_size(c.type);
      write_raw(c.data, bytes);
    }
    std::fclose(f_);
    f_ = nullptr;
  }
  ~BatchWriter() {
    if (f_) std::fclose(f_);
  }

 private:
  void write_raw(const void* p, uint64_t bytes) {
    if (bytes && std::fwrite(p, 1, bytes, f_) != bytes)
      throw std::runtime_error("write failed");
  }
  FILE* f_ = nullptr;
};

class BatchReader {
 public:
  explicit BatchReader(const std::string& path) {
    f_ = std::fopen(path.c_str(), "rb");
    if (!f_) throw std::runtime_error("cannot open: " + path);
    char magic[4];
    read_raw(magic, 4);
    if (std::memcmp(magic, "WSB1", 4) != 0)
      throw std::runtime_error("bad magic, not a WSB1 batch file: " + path);
    uint32_t version, ncols;
    read_raw(&version, 4);
    read_raw(&ncols, 4);
    read_raw(&nrows_, 8);
    if (version != 1) throw std::runtime_error("unsupported version");
    names_.resize(ncols);
    types_.resize(ncols);
    offsets_.resize(ncols);
    uint64_t off = 4 + 4 + 4 + 8 + static_cast<uint64_t>(ncols) * 24;
    for (uint32_t i = 0; i < ncols; ++i) {
      char name[16];
      uint32_t type, reserved;
      read_raw(name, 16);
      read_raw(&type, 4);
      read_raw(&reserved, 4);
      names_[i] = std::string(name, strnlen(name, 16));
      types_[i] = static_cast<ColType>(type);
      offsets_[i] = off;
      off += nrows_ * col_type_size(types_[i]);
    }
  }
  ~BatchReader() {
    if (f_) std::fclose(f_);
  }

  uint64_t nrows() const { return nrows_; }
  uint32_t ncols() const { return static_cast<uint32_t>(names_.size()); }

  int find_column(const std::string& name) const {
    for (size_t i = 0; i < names_.size(); ++i)
      if (names_[i] == name) return static_cast<int>(i);
    return -1;
  }

  ColType column_type(int idx) const { return types_[idx]; }

  // 读取第 col 列的 [row_begin, row_begin+count) 行到 dst。
  void read_rows(int col, uint64_t row_begin, uint64_t count, void* dst) {
    uint64_t elem = col_type_size(types_[col]);
    uint64_t off = offsets_[col] + row_begin * elem;
    if (::fseeko(f_, static_cast<off_t>(off), SEEK_SET) != 0)
      throw std::runtime_error("seek failed");
    if (count && std::fread(dst, elem, count, f_) != count)
      throw std::runtime_error("read failed");
  }

 private:
  void read_raw(void* p, uint64_t bytes) {
    if (bytes && std::fread(p, 1, bytes, f_) != bytes)
      throw std::runtime_error("read failed (truncated file?)");
  }
  FILE* f_ = nullptr;
  uint64_t nrows_ = 0;
  std::vector<std::string> names_;
  std::vector<ColType> types_;
  std::vector<uint64_t> offsets_;
};

}  // namespace ws
