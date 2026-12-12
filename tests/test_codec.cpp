#include <gtest/gtest.h>

#include "railrect/codec.hpp"

using namespace railrect;

TEST(CodecTest, DecodesUnicodeEscapesAndSurrogatePairs) {
  EscapeResult result = decodeEscapes("北京\\u897f-\\u4eac\\u5357");
  ASSERT_TRUE(result.ok) << result.error;
  EXPECT_EQ(result.text, "北京西-京南");

  EscapeResult emoji = decodeEscapes("\\uD83D\\uDE89");
  ASSERT_TRUE(emoji.ok) << emoji.error;
  EXPECT_EQ(emoji.text, "\xF0\x9F\x9A\x89");
}

TEST(CodecTest, RejectsIllegalEscapeAtBackslash) {
  EscapeResult result = decodeEscapes("abc\\qdef");
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(result.error_offset, 3U);
}

TEST(CodecTest, NormalizesFullWidthAndWhitespace) {
  EXPECT_EQ(normalizeChineseText("  北京　西 站 \n"), "北京 西 站");
  EXPECT_EQ(normalizeChineseText("Ｋ１０２＋３００"), "K102+300");
}

TEST(CodecTest, ParsesRailwayMileageAsMeters) {
  std::int64_t meters = 0;
  ASSERT_TRUE(parseMileageMeters("K102+300", meters));
  EXPECT_EQ(meters, 102300);
  ASSERT_TRUE(parseMileageMeters("105800", meters));
  EXPECT_EQ(meters, 105800);
  ASSERT_TRUE(parseMileageMeters("K0+000", meters));
  EXPECT_EQ(meters, 0);
  EXPECT_FALSE(parseMileageMeters("K1+1000", meters));
  EXPECT_FALSE(parseMileageMeters("not-mileage", meters));
  EXPECT_EQ(formatMileageKPlusM(102300), "K102+300");
}

TEST(CodecTest, ParsesIntegerPrefixes) {
  long long value = 0;
  ASSERT_TRUE(parseLeadingInteger("120 km/h", value));
  EXPECT_EQ(value, 120);
  EXPECT_TRUE(parseLeadingInteger("-7", value));
  EXPECT_EQ(value, -7);
  EXPECT_FALSE(parseLeadingInteger("abc", value));
}
