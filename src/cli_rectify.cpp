#include "astro/json.hpp"
#include "astro/rectifier.hpp"
#include "astro/stream_parser.hpp"

#include <chrono>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace astro;

namespace {

struct RunMode {
    enum class Type { Byte, ExactBytes, ChunkKiB, Full };
    Type type = Type::ChunkKiB;
    std::size_t chunk_size = 1024ULL * 1024ULL;
    std::string text = "chunk:1024";
};

RunMode parseMode(const std::string& value) {
    RunMode mode;
    if (value == "byte") {
        mode.type = RunMode::Type::Byte;
        mode.text = value;
        return mode;
    }
    if (value == "full") {
        mode.type = RunMode::Type::Full;
        mode.text = value;
        return mode;
    }
    if (value.rfind("bytes:", 0) == 0) {
        std::size_t size = static_cast<std::size_t>(
            std::stoull(value.substr(6)));
        if (size == 0) size = 1;
        mode.type = RunMode::Type::ExactBytes;
        mode.chunk_size = size;
        mode.text = value;
        return mode;
    }
    if (value.rfind("chunk:", 0) == 0) {
        std::size_t kib = static_cast<std::size_t>(
            std::stoull(value.substr(6)));
        if (kib == 0) kib = 1;
        mode.type = RunMode::Type::ChunkKiB;
        mode.chunk_size = kib * 1024ULL;
        mode.text = value;
        return mode;
    }
    throw std::runtime_error("unknown read mode: " + value);
}

std::vector<std::string> readCategories(const std::string& path) {
    std::vector<std::string> categories;
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open categories file: " + path);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line[first] == '#') continue;
        std::size_t last = line.find_last_not_of(" \t");
        categories.push_back(line.substr(first, last - first + 1));
    }
    return categories;
}

std::uint64_t peakRssKib() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmHWM:", 0) == 0) {
            std::istringstream iss(line.substr(6));
            std::uint64_t value = 0;
            iss >> value;
            return value;
        }
    }
    return 0;
}

void writeTarget(std::ostream& out, const TargetView& target) {
    out << "{\"target_id\":";
    writeJsonString(out, target.target_id);
    out << ",\"declared_category\":";
    writeJsonString(out, target.declared_category);
    out << ",\"category\":";
    writeJsonString(out, target.summary_category);
    out << ",\"revision\":" << target.revision
        << ",\"last_effective_revision\":" << target.last_effective_revision
        << ",\"status\":\"" << statusName(target.status) << '"'
        << ",\"known\":" << (target.known ? "true" : "false")
        << ",\"valid\":" << (target.valid ? "true" : "false")
        << ",\"dispatchable\":" << (target.dispatchable ? "true" : "false")
        << ",\"quality_class\":\"" << qualityName(target.quality) << '"'
        << ",\"revoke_reason\":";
    writeJsonString(out, target.revoke_reason);
    out << ",\"first_offset\":" << target.first_offset
        << ",\"last_offset\":" << target.last_offset
        << ",\"pending_since_offset\":" << target.pending_since_offset
        << ",\"fields\":[";
    for (std::size_t i = 0; i < target.fields.size(); ++i) {
        const FieldValue& field = target.fields[i];
        if (i) out << ',';
        out << "{\"key\":";
        writeJsonString(out, field.key);
        out << ",\"text\":";
        writeJsonString(out, field.text);
        out << ",\"line_offset\":" << field.line_offset
            << ",\"value_offset\":" << field.value_offset << '}';
    }
    out << "]}\n";
}

void writeSummary(std::ostream& out, const Summary& summary) {
    std::vector<std::pair<std::string, std::uint64_t>> categories(
        summary.categories.begin(), summary.categories.end());
    std::sort(categories.begin(), categories.end(),
              [](const auto& lhs, const auto& rhs) {
                  return lhs.first < rhs.first;
              });
    out << "{\"dispatchable\":" << summary.dispatchable
        << ",\"active\":" << summary.active
        << ",\"revoked\":" << summary.revoked
        << ",\"pending_correction\":" << summary.pending_correction
        << ",\"truncated\":" << summary.truncated
        << ",\"unknown_category\": " << summary.unknown_category
        << ",\"categories\":[";
    for (std::size_t i = 0; i < categories.size(); ++i) {
        if (i) out << ',';
        out << "{\"category\":";
        writeJsonString(out, categories[i].first);
        out << ",\"count\":" << categories[i].second << '}';
    }
    out << "]}\n";
}

void writeFinding(std::ostream& out, const Finding& finding) {
    out << "{\"category\":\"" << finding.category << '"'
        << ",\"target_id\":";
    writeJsonString(out, finding.target_id);
    out << ",\"detail\":";
    writeJsonString(out, finding.detail);
    out << ",\"offset\":" << finding.offset
        << ",\"field_offset\":" << finding.field_offset << "}\n";
}

void writeLatency(std::ostream& out, const LatencySample& sample) {
    out << "{\"target_id\":";
    writeJsonString(out, sample.target_id);
    out << ",\"doc_id\":";
    writeJsonString(out, sample.doc_id);
    out << ",\"reason\":";
    writeJsonString(out, sample.reason);
    out << ",\"end_offset\":" << sample.end_offset
        << ",\"revision\":" << sample.revision
        << ",\"latency_ns\":" << sample.latency_ns << "}\n";
}

void feedFile(std::ifstream& input, StreamParser& parser, const RunMode& mode) {
    constexpr std::size_t kIoBuffer = 1 << 20;
    std::vector<char> buffer(kIoBuffer);
    if (mode.type == RunMode::Type::Byte) {
        while (input) {
            input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            std::streamsize got = input.gcount();
            for (std::streamsize i = 0; i < got; ++i) {
                parser.feed(buffer.data() + i, 1);
            }
        }
        return;
    }
    if (mode.type == RunMode::Type::Full) {
        std::string content((std::istreambuf_iterator<char>(input)),
                           std::istreambuf_iterator<char>());
        parser.feed(content.data(), content.size());
        return;
    }

    std::string pending;
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        std::streamsize got = input.gcount();
        if (got <= 0) break;
        pending.append(buffer.data(), static_cast<std::size_t>(got));
        std::size_t consumed = 0;
        while (pending.size() - consumed >= mode.chunk_size) {
            parser.feed(pending.data() + consumed, mode.chunk_size);
            consumed += mode.chunk_size;
        }
        pending.erase(0, consumed);
    }
    if (!pending.empty()) parser.feed(pending.data(), pending.size());
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 3) {
            std::cerr <<
                "usage: astro_rectify <stream> <out_dir> [mode] "
                "[--categories file] [--query id]\n"
                "modes: byte | full | bytes:<n> | chunk:<KiB> (default chunk:1024)\n";
            return 2;
        }
        const std::string stream_path = argv[1];
        const std::string out_dir = argv[2];
        RunMode mode;
        std::string categories_path;
        std::string query_id;
        for (int i = 3; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "--categories") {
                if (++i >= argc) throw std::runtime_error("--categories needs a path");
                categories_path = argv[i];
            } else if (arg == "--query") {
                if (++i >= argc) throw std::runtime_error("--query needs an id");
                query_id = argv[i];
            } else if (arg.rfind("--mode=", 0) == 0) {
                mode = parseMode(arg.substr(7));
            } else if (arg.rfind("--categories=", 0) == 0) {
                categories_path = arg.substr(13);
            } else if (arg.rfind("--query=", 0) == 0) {
                query_id = arg.substr(8);
            } else if (!arg.empty() && arg[0] != '-') {
                mode = parseMode(arg);
            } else {
                throw std::runtime_error("unknown argument: " + arg);
            }
        }

        std::vector<std::string> categories;
        if (!categories_path.empty()) categories = readCategories(categories_path);
        fs::create_directories(out_dir);

        std::ifstream input(stream_path, std::ios::binary);
        if (!input) throw std::runtime_error("cannot open stream: " + stream_path);
        std::ofstream effective(out_dir + "/effective.jsonl", std::ios::binary);
        std::ofstream summary_out(out_dir + "/summary.json", std::ios::binary);
        std::ofstream findings_out(out_dir + "/findings.jsonl", std::ios::binary);
        std::ofstream latencies_out(out_dir + "/latencies.jsonl", std::ios::binary);
        if (!effective || !summary_out || !findings_out || !latencies_out) {
            throw std::runtime_error("cannot open output files in " + out_dir);
        }

        Rectifier rectifier(categories);
        StreamParser parser(rectifier);
        const auto start = std::chrono::steady_clock::now();
        feedFile(input, parser, mode);
        parser.finish();
        const auto end_rectify = std::chrono::steady_clock::now();

        for (const TargetView& target : rectifier.targets()) {
            writeTarget(effective, target);
        }
        writeSummary(summary_out, rectifier.summary());
        for (const Finding& finding : rectifier.findings()) {
            writeFinding(findings_out, finding);
        }
        for (const LatencySample& sample : rectifier.latencies()) {
            writeLatency(latencies_out, sample);
        }
        effective.flush();
        summary_out.flush();
        findings_out.flush();
        latencies_out.flush();
        const auto end = std::chrono::steady_clock::now();

        const double rectify_seconds =
            std::chrono::duration<double>(end_rectify - start).count();
        const double total_seconds =
            std::chrono::duration<double>(end - start).count();
        const std::uint64_t bytes = parser.bytes_seen();
        const double mib = static_cast<double>(bytes) / (1024.0 * 1024.0);
        const LatencyReport latency = rectifier.latencyReport();

        std::ofstream metrics(out_dir + "/metrics.json", std::ios::binary);
        metrics << "{\"stream\":";
        writeJsonString(metrics, stream_path);
        metrics << ",\"mode\":";
        writeJsonString(metrics, mode.text);
        metrics << ",\"bytes\":" << bytes
                << ",\"notices\":" << rectifier.notice_count()
                << ",\"targets\":" << rectifier.order().size()
                << ",\"findings\":" << rectifier.findings().size()
                << ",\"rectify_seconds\":" << rectify_seconds
                << ",\"total_seconds\":" << total_seconds
                << ",\"throughput_mib_per_s\":"
                << (rectify_seconds > 0 ? mib / rectify_seconds : 0.0)
                << ",\"peak_rss_kib\":" << peakRssKib()
                << ",\"latency\":{\"count\":" << latency.count
                << ",\"min_ns\":" << latency.min_ns
                << ",\"p50_ns\":" << latency.p50_ns
                << ",\"p95_ns\":" << latency.p95_ns
                << ",\"p99_ns\":" << latency.p99_ns
                << ",\"max_ns\":" << latency.max_ns << "}}\n";
        metrics.flush();

        std::cerr << "bytes=" << bytes << " notices=" << rectifier.notice_count()
                  << " targets=" << rectifier.order().size()
                  << " findings=" << rectifier.findings().size()
                  << " exits=" << latency.count
                  << " mode=" << mode.text
                  << " rectify=" << rectify_seconds << "s"
                  << " throughput=" <<
                         (rectify_seconds > 0 ? mib / rectify_seconds : 0.0)
                  << " MiB/s rss_hwm=" << peakRssKib() << " KiB"
                  << " p95=" << latency.p95_ns << "ns max="
                  << latency.max_ns << "ns\n";

        if (!query_id.empty()) {
            TargetView queried = rectifier.lookup(query_id);
            writeTarget(std::cout, queried);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "astro_rectify: " << error.what() << '\n';
        return 1;
    }
}
