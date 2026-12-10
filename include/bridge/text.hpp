#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bridge {

std::string_view trim_view(std::string_view text) noexcept;
std::string trim_copy(std::string_view text);
std::string normalize_name(std::string_view text);
bool parse_double(std::string_view text, double& value) noexcept;
bool parse_uint64(std::string_view text, std::uint64_t& value) noexcept;
bool is_comment_or_blank(std::string_view line) noexcept;
char detect_delimiter(std::string_view line) noexcept;
void split_fields(std::string_view line, char delimiter,
                  std::vector<std::string_view>& fields);
std::string file_stem(const std::string& path);
std::string lower_ascii(std::string_view text);

}  // namespace bridge
