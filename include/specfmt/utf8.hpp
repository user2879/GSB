#pragma once

#include <cstddef>
#include <cstdint>

namespace specfmt {

// Stable category numbering. Category 0 means "no illegal sequence".
enum class Category : std::uint8_t {
  none = 0,
  truncated = 1,
  overlong = 2,
  surrogate = 3,
  orphan_continuation = 4,
  invalid_continuation = 5,
  invalid_lead = 6,
  out_of_range = 7,
  count = 8,
};

constexpr int kCategoryCount = static_cast<int>(Category::count);
const char* category_name(Category category);
const char* category_name_zh(Category category);

// Incremental validator for one field body. Feed only bytes belonging to that
// field. finish() must be called exactly once at the declared field boundary;
// it turns an incomplete trailing multi-byte sequence into `truncated`.
class Utf8Validator {
 public:
  Utf8Validator() { reset(); }

  void reset();
  void feed(const std::uint8_t* data, std::size_t size);
  void finish();

  bool valid() const { return category_ == Category::none; }
  Category category() const { return category_; }
  std::uint32_t error_offset() const { return error_offset_; }

 private:
  void set_error(Category category, std::uint32_t offset);

  Category category_ = Category::none;
  std::uint32_t position_ = 0;
  std::uint32_t error_offset_ = 0;
  std::uint32_t lead_offset_ = 0;
  std::uint8_t state_ = 0;
};

}  // namespace specfmt
