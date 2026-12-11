#include <fstream>

#include "bitplane/descriptor.h"
#include "bitplane/encoding.h"
#include "gtest/gtest.h"

using namespace bitplane;

namespace {

std::string write_temp(const std::string& name, const std::string& body) {
    const std::string path =
        std::string(testing::TempDir()) + "/" + name;
    std::ofstream out(path);
    out << body;
    return path;
}

const char* kValidDescriptor =
    "record_count 16\n"
    "fields 1 2 3 4 8 12 16 24 1 5\n"
    "source_order LSB_FIRST\n"
    "target_order MSB_FIRST\n"
    "plane_count 76\n";

}  // namespace

TEST(DescriptorTest, ParsesAllFields) {
    const std::string path =
        write_temp("valid.desc", kValidDescriptor);
    BatchDescriptor descriptor = load_descriptor(path);
    EXPECT_EQ(descriptor.record_count, 16u);
    EXPECT_EQ(descriptor.fields.size(), 10u);
    EXPECT_EQ(descriptor.total_bits(), 76u);
    EXPECT_EQ(descriptor.plane_count, 76u);
    EXPECT_EQ(descriptor.source_order, BitOrder::LSB_FIRST);
    EXPECT_EQ(descriptor.target_order, BitOrder::MSB_FIRST);
}

TEST(DescriptorTest, SerializeRoundTrip) {
    const std::string path =
        write_temp("roundtrip.desc", kValidDescriptor);
    BatchDescriptor original = load_descriptor(path);
    const std::string serialized = serialize_descriptor(original);
    const std::string path2 = write_temp("roundtrip2.desc", serialized);
    BatchDescriptor restored = load_descriptor(path2);
    EXPECT_EQ(restored.record_count, original.record_count);
    EXPECT_EQ(restored.plane_count, original.plane_count);
    EXPECT_EQ(restored.source_order, original.source_order);
    EXPECT_EQ(restored.target_order, original.target_order);
    ASSERT_EQ(restored.fields.size(), original.fields.size());
    for (std::size_t index = 0; index < original.fields.size(); ++index) {
        EXPECT_EQ(restored.fields[index].width,
                  original.fields[index].width);
    }
}

TEST(DescriptorTest, RejectsPlaneCountMismatch) {
    const std::string body =
        "record_count 16\n"
        "fields 1 2 3 4\n"
        "source_order LSB_FIRST\n"
        "target_order LSB_FIRST\n"
        "plane_count 11\n";
    EXPECT_THROW(load_descriptor(write_temp("bad_planes.desc", body)),
                 DescriptorError);
}

TEST(DescriptorTest, RejectsFieldCountOutOfRange) {
    const std::string body =
        "record_count 16\n"
        "fields 1 2 3\n"
        "source_order LSB_FIRST\n"
        "target_order LSB_FIRST\n"
        "plane_count 6\n";
    EXPECT_THROW(load_descriptor(write_temp("bad_count.desc", body)),
                 DescriptorError);
}

TEST(DescriptorTest, RejectsFieldWidthOutOfRange) {
    const std::string body =
        "record_count 16\n"
        "fields 1 25 3 4\n"
        "source_order LSB_FIRST\n"
        "target_order LSB_FIRST\n"
        "plane_count 33\n";
    EXPECT_THROW(load_descriptor(write_temp("bad_width.desc", body)),
                 DescriptorError);
}

TEST(DescriptorTest, RejectsBadOrderKeyword) {
    const std::string body =
        "record_count 16\n"
        "fields 1 2 3 4\n"
        "source_order TOP_FIRST\n"
        "target_order LSB_FIRST\n"
        "plane_count 10\n";
    EXPECT_THROW(load_descriptor(write_temp("bad_order.desc", body)),
                 DescriptorError);
}

TEST(DescriptorTest, RejectsMissingSection) {
    const std::string body =
        "record_count 16\n"
        "fields 1 2 3 4\n"
        "source_order LSB_FIRST\n"
        "plane_count 10\n";
    EXPECT_THROW(load_descriptor(write_temp("missing.desc", body)),
                 DescriptorError);
}

TEST(DescriptorTest, ParsesAlternateLayouts) {
    const std::string body = std::string(kValidDescriptor) +
                             "layout 1 4 4 4 4 8 8 8 8 14 14\n";
    const std::string path = write_temp("alternate.desc", body);
    BatchDescriptor descriptor = load_descriptor(path);
    ASSERT_EQ(descriptor.alternate_layouts.size(), 1u);
    EXPECT_EQ(descriptor.alternate_layouts.front().size(), 10u);
    uint32_t total = 0;
    for (const FieldLayout& field : descriptor.alternate_layouts.front()) {
        total += field.width;
    }
    EXPECT_EQ(total, descriptor.plane_count);
}

TEST(DescriptorTest, RejectsAlternateLayoutWidthMismatch) {
    const std::string body = std::string(kValidDescriptor) +
                             "layout 1 4 4 4 4 8 8 8 8 8 8\n";
    EXPECT_THROW(
        load_descriptor(write_temp("bad_alternate.desc", body)),
        DescriptorError);
}
