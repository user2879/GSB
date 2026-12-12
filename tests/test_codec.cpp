#include "astro/codec.hpp"

#include <gtest/gtest.h>

using namespace astro;

TEST(CodecTest, DecodesPlainUtf8AndCommonEscapes) {
    std::string decoded;
    DecodeError error;
    ASSERT_TRUE(decodeEscaped(
        "猎户座 \\u730e\\u6237\\u5ea7 \\n \\t \\\\ \\\"",
        decoded, &error));
    EXPECT_EQ(error.category, "");
    EXPECT_EQ(decoded, "猎户座 猎户座 \n \t \\ \"");
    EXPECT_EQ(countReplacementCharacters(decoded), 0U);
}

TEST(CodecTest, DecodesSurrogatePairToUtf8) {
    std::string decoded;
    ASSERT_TRUE(decodeEscaped("galaxy=\\uD83C\\uDF0C", decoded));
    EXPECT_EQ(decoded, "galaxy=\xF0\x9F\x8C\x8C");
    EXPECT_EQ(countReplacementCharacters(decoded), 0U);
}

TEST(CodecTest, RejectsBadEscapeAndLoneSurrogate) {
    std::string decoded;
    DecodeError error;
    EXPECT_FALSE(decodeEscaped("a\\x20b", decoded, &error));
    EXPECT_EQ(error.category, "BAD_ESCAPE");

    EXPECT_FALSE(decodeEscaped("\\uD800", decoded, &error));
    EXPECT_EQ(error.category, "LONE_SURROGATE");

    EXPECT_FALSE(decodeEscaped("\\uDC00", decoded, &error));
    EXPECT_EQ(error.category, "LONE_SURROGATE");
}

TEST(CodecTest, WireEncodingRoundTripsChineseAndEmoji) {
    const std::string logical = "中文🌌\\\"\n";
    const std::string escaped = encodeWire(logical, true);
    EXPECT_NE(escaped.find("\\u4E2D"), std::string::npos);
    EXPECT_NE(escaped.find("\\uD83C\\uDF0C"), std::string::npos);
    std::string decoded;
    ASSERT_TRUE(decodeEscaped(escaped, decoded));
    EXPECT_EQ(decoded, logical);
    EXPECT_EQ(countReplacementCharacters(decoded), 0U);

    const std::string plain = encodeWire("中文", false);
    EXPECT_EQ(plain, "中文");
}
