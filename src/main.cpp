#include "calbatch/archive.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

void printUsage(std::ostream& out, const char* program) {
    out << "用法: " << program
        << " [archive] --input <批文件或目录>... --manifest <登记清单> --out <输出目录>"
        << " [--chunk-size <字节|4KiB|1MiB|8MiB>]\n";
    out << "示例:\n";
    out << "  " << program << " --input data/batch_001.bin data/batch_002.bin \\\n"
        << "         --manifest ledger.tsv --out out/run1 --chunk-size 1MiB\n";
}

std::string toLowerAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return text;
}

std::size_t parseChunkSize(const std::string& raw) {
    std::string text = raw;
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.erase(text.begin());
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.pop_back();
    }
    if (text.empty()) {
        throw std::runtime_error("--chunk-size 取值为空");
    }

    std::size_t index = 0;
    uint64_t number = 0;
    bool saw_digit = false;
    while (index < text.size() && text[index] >= '0' && text[index] <= '9') {
        saw_digit = true;
        const uint64_t digit = static_cast<uint64_t>(text[index] - '0');
        if (number > (UINT64_MAX - digit) / 10) {
            throw std::runtime_error("--chunk-size 数值溢出: " + raw);
        }
        number = number * 10 + digit;
        ++index;
    }
    if (!saw_digit) {
        throw std::runtime_error("--chunk-size 需要以数字开头: " + raw);
    }

    std::string suffix = toLowerAscii(text.substr(index));
    while (!suffix.empty() && std::isspace(static_cast<unsigned char>(suffix.front()))) {
        suffix.erase(suffix.begin());
    }

    uint64_t multiplier = 1;
    if (suffix.empty() || suffix == "b" || suffix == "bytes" || suffix == "byte") {
        multiplier = 1;
    } else if (suffix == "k" || suffix == "kb" || suffix == "kib") {
        multiplier = 1024ull;
    } else if (suffix == "m" || suffix == "mb" || suffix == "mib") {
        multiplier = 1024ull * 1024ull;
    } else if (suffix == "g" || suffix == "gb" || suffix == "gib") {
        multiplier = 1024ull * 1024ull * 1024ull;
    } else {
        throw std::runtime_error("不支持的 --chunk-size 后缀: " + raw +
                                 "（支持 b/kb/kib/mb/mib/gb/gib）");
    }

    if (number > UINT64_MAX / multiplier) {
        throw std::runtime_error("--chunk-size 数值溢出: " + raw);
    }
    const uint64_t value = number * multiplier;
    if (value == 0) {
        throw std::runtime_error("--chunk-size 必须大于 0");
    }
    return static_cast<std::size_t>(value);
}

bool isOption(const std::string& argument) {
    return argument.rfind("--", 0) == 0;
}

std::string optionValue(const std::string& argument, const std::string& name) {
    const std::string prefix = name + "=";
    if (argument.rfind(prefix, 0) == 0) {
        return argument.substr(prefix.size());
    }
    return {};
}

} // namespace

int main(int argc, char** argv) {
    using calbatch::ArchiveEngine;
    using calbatch::ArchiveOptions;

    ArchiveOptions options;
    std::string manifest;
    std::string output_dir;

    std::vector<std::string> arguments;
    for (int i = 1; i < argc; ++i) arguments.emplace_back(argv[i]);

    std::size_t index = 0;
    if (!arguments.empty() && arguments[0] == "archive") {
        index = 1;
    }

    try {
        while (index < arguments.size()) {
            const std::string argument = arguments[index];

            if (argument == "-h" || argument == "--help") {
                printUsage(std::cout, argv[0]);
                return 0;
            }

            if (argument == "--input" || argument == "-i") {
                ++index;
                while (index < arguments.size() && !isOption(arguments[index])) {
                    options.inputs.push_back(arguments[index]);
                    ++index;
                }
                continue;
            }
            if (const std::string value = optionValue(argument, "--input"); !value.empty()) {
                options.inputs.push_back(value);
                ++index;
                while (index < arguments.size() && !isOption(arguments[index])) {
                    options.inputs.push_back(arguments[index]);
                    ++index;
                }
                continue;
            }

            if (argument == "--manifest" || argument == "-m") {
                if (index + 1 >= arguments.size()) {
                    throw std::runtime_error("--manifest 缺少路径参数");
                }
                manifest = arguments[++index];
                ++index;
                continue;
            }
            if (const std::string value = optionValue(argument, "--manifest"); !value.empty()) {
                manifest = value;
                ++index;
                continue;
            }

            if (argument == "--out" || argument == "-o") {
                if (index + 1 >= arguments.size()) {
                    throw std::runtime_error("--out 缺少目录参数");
                }
                output_dir = arguments[++index];
                ++index;
                continue;
            }
            if (const std::string value = optionValue(argument, "--out"); !value.empty()) {
                output_dir = value;
                ++index;
                continue;
            }

            if (argument == "--chunk-size") {
                if (index + 1 >= arguments.size()) {
                    throw std::runtime_error("--chunk-size 缺少取值");
                }
                options.chunk_size = parseChunkSize(arguments[++index]);
                ++index;
                continue;
            }
            if (const std::string value = optionValue(argument, "--chunk-size"); !value.empty()) {
                options.chunk_size = parseChunkSize(value);
                ++index;
                continue;
            }

            if (isOption(argument)) {
                throw std::runtime_error("未知参数: " + argument);
            }

            options.inputs.push_back(argument);
            ++index;
        }

        if (options.inputs.empty()) {
            throw std::runtime_error("至少需要一个 --input 批文件或目录");
        }
        if (manifest.empty()) {
            throw std::runtime_error("必须通过 --manifest 指定实验室逐站批次登记清单");
        }
        if (output_dir.empty()) {
            throw std::runtime_error("必须通过 --out 指定结论输出目录");
        }
        options.manifest_path = manifest;
        options.output_dir = output_dir;

        ArchiveEngine engine;
        const calbatch::ArchiveResult result = engine.run(options);

        std::ostringstream summary;
        summary << "{\"ok\":true"
                << ",\"elapsed_seconds\":" << result.elapsed_seconds
                << ",\"peak_rss_kib\":" << result.peak_rss_kib
                << ",\"input_bytes\":" << result.total_input_bytes
                << ",\"complete_blocks\":" << result.complete_blocks
                << ",\"accepted_records\":" << result.accepted_records
                << ",\"zero_sectors\":" << result.zero_sectors
                << ",\"tail_fragments\":" << result.tail_fragments
                << ",\"malformed_records\":" << result.malformed_records
                << ",\"stations\":" << result.station_count
                << ",\"batch_conclusions\":" << result.batch_conclusion_count
                << ",\"cross_file_batches\":" << result.cross_file_batch_count
                << ",\"duplicate_batch_conclusions\":" << result.duplicate_batch_conclusions
                << ",\"identity_difference\":" << result.identity_difference
                << ",\"matched_stations\":" << result.matched_stations
                << ",\"anomalous_stations\":" << result.anomalous_station_count
                << ",\"selected_performance_band\":\""
                << result.selected_performance_band << "\""
                << ",\"output_dir\":\"" << output_dir << "\"}\n";
        std::cout << summary.str();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "calbatch_archive: 归档失败: " << error.what() << '\n';
        printUsage(std::cerr, argv[0]);
        return 2;
    }
}
