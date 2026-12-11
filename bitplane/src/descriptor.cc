#include "bitplane/descriptor.h"

#include <algorithm>
#include <fstream>
#include <sstream>

namespace bitplane {
namespace {

std::string trim(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() &&
           std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

BitOrder parse_order(const std::string& token, const std::string& key) {
    if (token == "LSB_FIRST") return BitOrder::LSB_FIRST;
    if (token == "MSB_FIRST") return BitOrder::MSB_FIRST;
    throw DescriptorError("invalid " + key + " value: " + token);
}

std::vector<FieldLayout> parse_widths(std::istringstream& line,
                                      const std::string& label) {
    std::vector<FieldLayout> layout;
    int width = 0;
    while (line >> width) {
        if (width < 1 || width > 24) {
            throw DescriptorError(label +
                                  " field width outside 1..24: " +
                                  std::to_string(width));
        }
        layout.push_back(FieldLayout{static_cast<uint8_t>(width)});
    }
    if (layout.size() < 4 || layout.size() > 32) {
        throw DescriptorError(label +
                              " field count outside 4..32: " +
                              std::to_string(layout.size()));
    }
    return layout;
}

uint32_t sum_widths(const std::vector<FieldLayout>& layout) {
    uint32_t total = 0;
    for (const FieldLayout& field : layout) total += field.width;
    return total;
}

}  // namespace

BatchDescriptor load_descriptor(const std::string& path) {
    std::ifstream input(path);
    if (!input) {
        throw DescriptorError("cannot open descriptor: " + path);
    }

    BatchDescriptor descriptor;
    bool has_count = false;
    bool has_fields = false;
    bool has_source = false;
    bool has_target = false;
    bool has_planes = false;

    std::string raw_line;
    std::size_t line_no = 0;
    while (std::getline(input, raw_line)) {
        ++line_no;
        std::string line = trim(raw_line);
        if (line.empty() || line[0] == '#') continue;

        std::istringstream tokens(line);
        std::string key;
        if (!(tokens >> key)) continue;

        if (key == "record_count") {
            uint64_t count = 0;
            if (!(tokens >> count) || count == 0 ||
                count > 50000000ULL) {
                throw DescriptorError(
                    "line " + std::to_string(line_no) +
                    ": invalid record_count");
            }
            descriptor.record_count = static_cast<uint32_t>(count);
            has_count = true;
        } else if (key == "fields") {
            descriptor.fields = parse_widths(tokens, "base");
            has_fields = true;
        } else if (key == "source_order") {
            std::string value;
            if (!(tokens >> value)) {
                throw DescriptorError("line " +
                                      std::to_string(line_no) +
                                      ": missing source_order");
            }
            descriptor.source_order = parse_order(value, "source_order");
            has_source = true;
        } else if (key == "target_order") {
            std::string value;
            if (!(tokens >> value)) {
                throw DescriptorError("line " +
                                      std::to_string(line_no) +
                                      ": missing target_order");
            }
            descriptor.target_order = parse_order(value, "target_order");
            has_target = true;
        } else if (key == "plane_count") {
            uint32_t planes = 0;
            if (!(tokens >> planes) || planes == 0 || planes > 768) {
                throw DescriptorError("line " +
                                      std::to_string(line_no) +
                                      ": invalid plane_count");
            }
            descriptor.plane_count = planes;
            has_planes = true;
        } else if (key == "layout") {
            uint32_t id = 0;
            if (!(tokens >> id) || id == 0) {
                throw DescriptorError("line " +
                                      std::to_string(line_no) +
                                      ": invalid layout id");
            }
            std::vector<FieldLayout> alternate = parse_widths(tokens, "layout");
            if (sum_widths(alternate) != descriptor.plane_count) {
                throw DescriptorError(
                    "line " + std::to_string(line_no) +
                    ": alternate layout width sum != plane_count");
            }
            if (descriptor.alternate_layouts.size() < id) {
                descriptor.alternate_layouts.resize(id);
            }
            descriptor.alternate_layouts[id - 1] = std::move(alternate);
        } else {
            throw DescriptorError("line " + std::to_string(line_no) +
                                  ": unknown key: " + key);
        }
    }

    if (!has_count || !has_fields || !has_source || !has_target ||
        !has_planes) {
        throw DescriptorError(
            "descriptor missing one of record_count/fields/source_order/"
            "target_order/plane_count");
    }
    if (sum_widths(descriptor.fields) != descriptor.plane_count) {
        throw DescriptorError(
            "base field width sum does not match plane_count");
    }
    for (const auto& alternate : descriptor.alternate_layouts) {
        if (alternate.empty()) {
            throw DescriptorError("alternate layout id has a gap");
        }
    }
    return descriptor;
}

std::string serialize_descriptor(const BatchDescriptor& descriptor) {
    std::ostringstream out;
    out << "record_count " << descriptor.record_count << '\n';
    out << "fields";
    for (const FieldLayout& field : descriptor.fields) {
        out << ' ' << static_cast<int>(field.width);
    }
    out << '\n';
    out << "source_order " << bit_order_name(descriptor.source_order) << '\n';
    out << "target_order " << bit_order_name(descriptor.target_order) << '\n';
    out << "plane_count " << descriptor.plane_count << '\n';
    for (std::size_t id = 0; id < descriptor.alternate_layouts.size();
         ++id) {
        out << "layout " << (id + 1);
        for (const FieldLayout& field : descriptor.alternate_layouts[id]) {
            out << ' ' << static_cast<int>(field.width);
        }
        out << '\n';
    }
    return out.str();
}

}  // namespace bitplane
