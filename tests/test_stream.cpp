#include "astro/rectifier.hpp"
#include "astro/codec.hpp"
#include "astro/stream_parser.hpp"

#include <gtest/gtest.h>

#include <sstream>

using namespace astro;

namespace {

struct Signature {
    std::string id;
    std::string status;
    std::string category;
    std::string summary;
    std::uint64_t revision = 0;
    bool dispatchable = false;
    std::string quality;
    std::vector<std::pair<std::string, std::string>> fields;
    bool operator==(const Signature& other) const {
        return id == other.id && status == other.status &&
               category == other.category && summary == other.summary &&
               revision == other.revision &&
               dispatchable == other.dispatchable &&
               quality == other.quality && fields == other.fields;
    }
};

std::vector<Signature> signature(const Rectifier& rectifier) {
    std::vector<Signature> result;
    for (const TargetView& target : rectifier.targets()) {
        Signature item;
        item.id = target.target_id;
        item.status = statusName(target.status);
        item.category = target.declared_category;
        item.summary = target.summary_category;
        item.revision = target.revision;
        item.dispatchable = target.dispatchable;
        item.quality = qualityName(target.quality);
        for (const FieldValue& field : target.fields) {
            item.fields.emplace_back(field.key, field.text);
        }
        result.push_back(std::move(item));
    }
    return result;
}

Rectifier process(const std::string& stream, std::size_t chunk_size,
                  const std::vector<std::string>& categories) {
    Rectifier rectifier(categories);
    StreamParser parser(rectifier);
    for (std::size_t offset = 0; offset < stream.size();
         offset += chunk_size) {
        std::size_t size = std::min(chunk_size, stream.size() - offset);
        parser.feed(stream.data() + offset, size);
    }
    parser.finish();
    return rectifier;
}

const std::string kStream =
    "ASTRO|1|D1|CAND|T-\xE4\xB8\xAD\xE6\x96\x87|1|\xE8\xB6\x85\xE6\x96\xB0\xE6\x98\x9F|"
    "2026-12-12T01:00:00Z\n"
    "target_name=\\u4e2d\\u6587\\u76ee\\u6807 \\uD83C\\uDF0C\n"
    "coords=12h00m +30d00\n"
    "note=path\\\\to\\nnext\n"
    "END|D1\n"
    "ASTRO|1|D2|CANC|T-\xE4\xB8\xAD\xE6\x96\x87|2|DATA_QUALITY|2026-12-12T01:01:00Z\n"
    "END|D2\n"
    "ASTRO|1|D3|CONF|T-\xE4\xB8\xAD\xE6\x96\x87|3|\xE5\xBF\xAB\\u5C04\\u7535\\u66B4|"
    "2026-12-12T01:02:00Z\n"
    "target_name=\xE5\x86\x8D\xE7\xA1\xAE\xE8\xAE\xA4\n"
    "coords=12h01m +30d01\n"
    "END|D3\n"
    "ASTRO|1|D4|CAND|EMPTY|1|\xE6\x96%B0\xE6\x98\x9F|2026-12-12T01:03:00Z\n"
    "target_name=\n"
    "END|D4\n"
    "ASTRO|1|D5|CAND|ONE|1|\xE5\x8F\x98\xE6\x98\x9F|2026-12-12T01:04:00Z\n"
    "only=single\n"
    "END|D5\n"
    "ASTRO|1|D6|CAND|TRUNC|1|\xE5\x8F\x98\xE6\x98\x9F|2026-12-12T01:05:00Z\n"
    "target_name=\xE5\x8D\x8A\xE6\x88\xAA";

}  // namespace

TEST(StreamParserTest, ChunkBoundariesProduceIdenticalFinalState) {
    const std::vector<std::string> categories = {
        "超新星", "快速射电暴", "新星", "变星"};
    std::vector<Signature> baseline = signature(process(kStream, 1 << 20,
                                                      categories));
    for (std::size_t chunk : {1U, 2U, 3U, 5U, 7U, 13U, 37U, 128U, 4096U}) {
        Rectifier rectifier = process(kStream, chunk, categories);
        EXPECT_EQ(signature(rectifier), baseline) << "chunk=" << chunk;
    }
}

TEST(StreamParserTest, EveryByteSplitPreservesEscapedChineseAndSurrogate) {
    const std::string d1_terminator = "END|D1\n";
    const std::size_t d1_end = kStream.find(d1_terminator);
    ASSERT_NE(d1_end, std::string::npos);
    const std::string d1_block =
        kStream.substr(0, d1_end + d1_terminator.size());

    auto processTwoFeeds = [](const std::string& stream, std::size_t split,
                              const std::vector<std::string>& categories) {
        Rectifier rectifier(categories);
        StreamParser parser(rectifier);
        const std::string first = stream.substr(0, split);
        const std::string second = stream.substr(split);
        parser.feed(first.data(), first.size());
        parser.feed(second.data(), second.size());
        parser.finish();
        return rectifier;
    };

    const std::vector<std::string> categories = {
        "超新星", "快速射电暴", "新星", "变星"};

    // Every cut inside the escape/surrogate-rich first block reconstructs
    // the exact logical Chinese + emoji value.
    for (std::size_t split = 0; split <= d1_block.size(); ++split) {
        Rectifier rectifier = processTwoFeeds(d1_block, split, categories);
        TargetView target = rectifier.lookup("T-中文");
        ASSERT_EQ(target.status, TargetStatus::Active) << "split=" << split;
        ASSERT_FALSE(target.fields.empty());
        EXPECT_EQ(target.fields.front().text, "中文目标 🌌")
            << "split=" << split;
        EXPECT_EQ(countReplacementCharacters(target.fields.front().text), 0U);
    }

    // The complete multi-document stream converges to the D3 reconfirmation
    // snapshot no matter where the two feeds are cut.
    for (std::size_t split = 0; split <= kStream.size(); ++split) {
        Rectifier rectifier = processTwoFeeds(kStream, split, categories);
        TargetView target = rectifier.lookup("T-中文");
        ASSERT_EQ(target.status, TargetStatus::Active) << "split=" << split;
        EXPECT_EQ(target.revision, 3U) << "split=" << split;
        EXPECT_EQ(target.fields.front().text, "再确认") << "split=" << split;
        EXPECT_EQ(countReplacementCharacters(target.fields.front().text), 0U);
    }
}

TEST(StreamParserTest, EdgeClassesAndOffsetsAreReported) {
    Rectifier rectifier = process(kStream, 17, {"超新星", "快速射电暴", "新星", "变星"});
    std::size_t empty_count = 0;
    std::size_t single_count = 0;
    std::size_t trunc_count = 0;
    for (const Finding& finding : rectifier.findings()) {
        if (finding.category == "EMPTY_FIELD") ++empty_count;
        if (finding.category == "SINGLE_FIELD") ++single_count;
        if (finding.category == "TRUNCATED_TARGET") ++trunc_count;
        EXPECT_GE(finding.offset, 0U);
        EXPECT_LE(finding.offset, kStream.size());
    }
    EXPECT_GE(empty_count, 1U);
    EXPECT_GE(single_count, 1U);
    EXPECT_GE(trunc_count, 1U);

    TargetView empty = rectifier.lookup("EMPTY");
    EXPECT_EQ(empty.quality, QualityClass::EmptyField);
    EXPECT_TRUE(empty.dispatchable);
    TargetView one = rectifier.lookup("ONE");
    EXPECT_EQ(one.quality, QualityClass::SingleField);
    TargetView truncated = rectifier.lookup("TRUNC");
    EXPECT_EQ(truncated.status, TargetStatus::Truncated);
    EXPECT_FALSE(truncated.dispatchable);
}

TEST(StreamParserTest, RevocationLatencySampleExistsForStreamRevoke) {
    Rectifier rectifier = process(kStream, 3, {"超新星", "快速射电暴", "新星", "变星"});
    ASSERT_EQ(rectifier.latencyReport().count, 1U);
    const LatencySample& sample = rectifier.latencies().front();
    EXPECT_EQ(sample.target_id, "T-中文");
    EXPECT_GT(sample.latency_ns, 0);
    EXPECT_LT(sample.latency_ns, 120'000'000LL);
}
