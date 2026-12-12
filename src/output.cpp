#include "calbatch/output.hpp"

#include <cmath>
#include <iomanip>
#include <sstream>

namespace calbatch {

namespace {

std::string joinStrings(const std::vector<std::string>& values, const std::string& separator) {
    std::ostringstream out;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out << separator;
        out << values[i];
    }
    return out.str();
}

std::string formatDouble(double value, int precision = 6) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(precision) << value;
    return out.str();
}

bool meetsFastBand(const ArchiveResult& result) {
    return result.elapsed_seconds <= 22.0 && result.peak_rss_kib <= 128ull * 1024ull;
}

bool meetsLowMemoryBand(const ArchiveResult& result) {
    return result.elapsed_seconds <= 38.0 && result.peak_rss_kib <= 72ull * 1024ull;
}

} // namespace

std::string jsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (unsigned char ch : value) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    std::ostringstream escaped;
                    escaped << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                            << static_cast<unsigned int>(ch);
                    out += escaped.str();
                } else {
                    out.push_back(static_cast<char>(ch));
                }
        }
    }
    return out;
}

std::string tsvEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (char raw : value) {
        unsigned char ch = static_cast<unsigned char>(raw);
        if (ch == '\\') out += "\\\\";
        else if (ch == '\t') out += "\\t";
        else if (ch == '\n') out += "\\n";
        else if (ch == '\r') out += "\\r";
        else out.push_back(raw);
    }
    return out;
}

ClassificationSink::ClassificationSink(const std::string& output_dir) {
    tsv_.open(output_dir + "/classifications.tsv", std::ios::trunc);
    jsonl_.open(output_dir + "/classifications.jsonl", std::ios::trunc);
    if (!tsv_ || !jsonl_) {
        throw std::runtime_error("无法创建分类输出文件: " + output_dir);
    }
    tsv_ << "sequence\tcategory\tadmissible\tfile_index\tfile_name\tstart_offset\tend_offset\t"
            "record_start\trecord_end\tcontent_start\tcontent_end\thas_station\tstation_id\t"
            "has_batch\tbatch_id\tdetail\n";
}

void ClassificationSink::write(const ClassificationEntry& entry) {
    const uint64_t sequence = ++sequence_;
    tsv_ << sequence << '\t' << entry.kind << '\t' << entry.admissible << '\t'
         << entry.file_index << '\t' << tsvEscape(entry.file_name) << '\t'
         << entry.start_offset << '\t' << entry.end_offset << '\t'
         << entry.record_start << '\t' << entry.record_end << '\t'
         << entry.content_start << '\t' << entry.content_end << '\t'
         << (entry.has_station ? 1 : 0) << '\t' << entry.station_id << '\t'
         << (entry.has_batch ? 1 : 0) << '\t' << entry.batch_id << '\t'
         << tsvEscape(entry.detail) << '\n';

    std::ostringstream json;
    json << '{'
         << "\"sequence\":" << sequence << ','
         << "\"category\":\"" << jsonEscape(entry.kind) << "\","
         << "\"admissible\":" << (entry.admissible == "true" ? "true" : "false") << ','
         << "\"file_index\":" << entry.file_index << ','
         << "\"file_name\":\"" << jsonEscape(entry.file_name) << "\","
         << "\"start_offset\":" << entry.start_offset << ','
         << "\"end_offset\":" << entry.end_offset << ','
         << "\"record_start_offset\":" << entry.record_start << ','
         << "\"record_end_offset\":" << entry.record_end << ','
         << "\"measurement_start_offset\":" << entry.content_start << ','
         << "\"measurement_end_offset\":" << entry.content_end << ','
         << "\"has_station_id\":" << (entry.has_station ? "true" : "false") << ','
         << "\"station_id\":" << entry.station_id << ','
         << "\"has_batch_id\":" << (entry.has_batch ? "true" : "false") << ','
         << "\"batch_id\":" << entry.batch_id << ','
         << "\"detail\":\"" << jsonEscape(entry.detail) << "\"}\n";
    jsonl_ << json.str();
}

void ClassificationSink::close() {
    tsv_.close();
    jsonl_.close();
}

void writeStationSummary(const std::string& path, const ArchiveResult& result) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) throw std::runtime_error("无法写入 " + path);
    out << "station_id\tin_manifest\tobserved\texpected_records\tobserved_records\t"
           "manifest_batch_count\tobserved_batch_count\tzero_sectors\ttail_fragments\t"
           "count_match\tbatch_set_match\tmatch\taction_code\trecommendation\n";
    for (const StationReport& station : result.stations) {
        out << station.station_id << '\t'
            << (station.in_manifest ? 1 : 0) << '\t'
            << (station.observed ? 1 : 0) << '\t'
            << station.expected_records << '\t'
            << station.observed_records << '\t'
            << station.manifest_batch_count << '\t'
            << station.observed_batch_count << '\t'
            << station.zero_sectors << '\t'
            << station.tail_fragments << '\t'
            << (station.count_match ? 1 : 0) << '\t'
            << (station.batch_set_match ? 1 : 0) << '\t'
            << (station.match ? 1 : 0) << '\t'
            << station.action_code << '\t'
            << tsvEscape(station.recommendation) << '\n';
    }
}

void writeBatchSummary(const std::string& path, const ArchiveResult& result) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) throw std::runtime_error("无法写入 " + path);
    out << "station_id\tbatch_id\tin_manifest\tobserved\tstatus\taction_code\t"
           "source_file_count\tcross_file\tsource_files\tcomplete_blocks\taccepted_records\t"
           "zero_sectors\ttail_fragments\tmalformed_records\tobserved_over_limit\t"
           "expected_records\trecord_delta\trecord_match\texpected_over_limit\t"
           "over_limit_delta\tover_limit_match\trecommendation\n";
    for (const BatchReport& batch : result.batches) {
        out << batch.key.station_id << '\t'
            << batch.key.batch_id << '\t'
            << (batch.in_manifest ? 1 : 0) << '\t'
            << (batch.observed ? 1 : 0) << '\t'
            << batch.status << '\t'
            << batch.action_code << '\t'
            << batch.source_file_count << '\t'
            << (batch.cross_file ? 1 : 0) << '\t'
            << tsvEscape(joinStrings(batch.source_files, "|")) << '\t'
            << batch.complete_blocks << '\t'
            << batch.accepted_records << '\t'
            << batch.zero_sectors << '\t'
            << batch.tail_fragments << '\t'
            << batch.malformed_records << '\t'
            << batch.observed_over_limit << '\t'
            << batch.expected_records << '\t'
            << batch.record_delta << '\t'
            << (batch.record_match ? 1 : 0) << '\t'
            << batch.expected_over_limit << '\t'
            << batch.over_limit_delta << '\t'
            << (batch.over_limit_match ? 1 : 0) << '\t'
            << tsvEscape(batch.recommendation) << '\n';
    }
}

void writeDifferences(const std::string& path, const ArchiveResult& result) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) throw std::runtime_error("无法写入 " + path);
    out << "scope\tstation_id\tbatch_id\tissue_type\texpected_records\tobserved_records\t"
           "record_delta\texpected_over_limit\tobserved_over_limit\tover_limit_delta\t"
           "evidence\taction_code\trecommended_action\n";
    for (const DifferenceReport& difference : result.differences) {
        out << difference.scope << '\t'
            << difference.station_id << '\t'
            << difference.batch_id << '\t'
            << difference.issue_type << '\t'
            << difference.expected_records << '\t'
            << difference.observed_records << '\t'
            << difference.record_delta << '\t'
            << difference.expected_over_limit << '\t'
            << difference.observed_over_limit << '\t'
            << difference.over_limit_delta << '\t'
            << tsvEscape(difference.evidence) << '\t'
            << difference.action_code << '\t'
            << tsvEscape(difference.recommendation) << '\n';
    }
}

void writeArchiveReport(const std::string& path, const ArchiveResult& result) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) throw std::runtime_error("无法写入 " + path);

    const double rss_mib = static_cast<double>(result.peak_rss_kib) / 1024.0;
    out << "CAL64 计量校准批次归档结论\n";
    out << "==========================\n\n";
    out << "一、整批总量\n";
    out << "- 批文件数：" << result.files.size() << "\n";
    out << "- 输入字节数：" << result.total_input_bytes << "\n";
    out << "- 完整 64 B 记录块：" << result.complete_blocks << "\n";
    out << "- 采信检定记录：" << result.accepted_records << "\n";
    out << "- 全零测量扇区（不可采信）：" << result.zero_sectors << "\n";
    out << "- 文件尾部半条记录：" << result.tail_fragments << "\n";
    out << "- 其他结构异常块：" << result.malformed_records << "\n\n";

    out << "二、按站和批次合并\n";
    out << "- 站点数：" << result.station_count << "\n";
    out << "- 唯一站批批次结论数：" << result.batch_conclusion_count << "\n";
    out << "- 跨文件延续批次：" << result.cross_file_batch_count << "\n";
    out << "- 重复计入批次结论数：" << result.duplicate_batch_conclusions << "\n";
    out << "- 站级合计与站下批次实收之和差额：" << result.identity_difference << "\n";
    out << "- 登记站点数：" << result.manifest_station_count << "，登记站批行数："
        << result.manifest_batch_count << "\n";
    out << "- 严格吻合站点数：" << result.matched_stations << " / " << result.station_count << "\n";
    out << "- 条数与超限均吻合的登记站批行：" << result.matched_ledger_rows << " / "
        << result.manifest_batch_count << "\n";
    out << "- 存在差异的异常站点数：" << result.anomalous_station_count << "\n\n";

    out << "三、显式分类边界\n";
    out << "- 尾部半条与全零扇区的逐文件偏移、长度、可解码站批和类别见 classifications.tsv / classifications.jsonl。\n";
    out << "- 两类内容均不进入任何站点采信条数；全零测量扇区一律标记 admissible=false。\n";
    out << "- 读取块在 4 KiB 至 8 MiB 间变化或块边界落在编号字段中间时，由 64 B 成帧器跨块拼接，语义结果不变。\n\n";

    out << "四、逐站逐批次差异与处置\n";
    if (result.differences.empty()) {
        out << "- 无登记差异；全部登记站批的条数和超限计数吻合。\n";
    } else {
        for (const DifferenceReport& difference : result.differences) {
            out << "- 站 " << difference.station_id << " / 批 " << difference.batch_id
                << " [" << difference.issue_type << "]：登记条数 " << difference.expected_records
                << "，实收采信 " << difference.observed_records << "，条数差 " << difference.record_delta
                << "；登记超限 " << difference.expected_over_limit << "，实收超限 "
                << difference.observed_over_limit << "，超限差 " << difference.over_limit_delta << "。\n";
            out << "  证据：" << difference.evidence << "\n";
            out << "  处置：" << difference.recommendation << "\n";
        }
    }
    out << "\n完整机器清单：station_summary.tsv、batch_summary.tsv、differences.tsv、classifications.jsonl、summary.json。\n\n";

    out << "五、资源与验收组合\n";
    out << std::fixed << std::setprecision(3);
    out << "- 端到端归档耗时（解析开始至结论/清单写就）：" << result.elapsed_seconds << " s\n";
    out << std::setprecision(2);
    out << "- 进程峰值 RSS：" << result.peak_rss_kib << " KiB（" << rss_mib << " MiB）\n";
    out << "- 组合 A（<=22 s 且 <=128 MiB）：" << (meetsFastBand(result) ? "成立" : "不成立") << "\n";
    out << "- 组合 B（<=38 s 且 <=72 MiB）：" << (meetsLowMemoryBand(result) ? "成立" : "不成立") << "\n";
}

void writeSummaryJson(const std::string& path, const ArchiveResult& result) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) throw std::runtime_error("无法写入 " + path);

    const double rss_mib = static_cast<double>(result.peak_rss_kib) / 1024.0;
    out << "{\n";
    out << "  \"schema\": \"calbatch-archive-summary/v1\",\n";
    out << "  \"format\": \"CAL64-RECORD-V1\",\n";
    out << "  \"output_dir\": \"" << jsonEscape(result.output_dir) << "\",\n";
    out << "  \"timing_seconds\": " << formatDouble(result.elapsed_seconds, 6) << ",\n";
    out << "  \"peak_rss_kib\": " << result.peak_rss_kib << ",\n";
    out << "  \"peak_rss_mib\": " << formatDouble(rss_mib, 3) << ",\n";
    out << "  \"performance_band_a_22s_128mib\": " << (meetsFastBand(result) ? "true" : "false") << ",\n";
    out << "  \"performance_band_b_38s_72mib\": " << (meetsLowMemoryBand(result) ? "true" : "false") << ",\n";
    out << "  \"selected_performance_band\": \"" << jsonEscape(result.selected_performance_band) << "\",\n";
    out << "  \"counts\": {\n";
    out << "    \"files\": " << result.files.size() << ",\n";
    out << "    \"input_bytes\": " << result.total_input_bytes << ",\n";
    out << "    \"complete_64b_blocks\": " << result.complete_blocks << ",\n";
    out << "    \"accepted_records\": " << result.accepted_records << ",\n";
    out << "    \"zero_measurement_sectors\": " << result.zero_sectors << ",\n";
    out << "    \"truncated_tail_fragments\": " << result.tail_fragments << ",\n";
    out << "    \"malformed_records\": " << result.malformed_records << ",\n";
    out << "    \"stations\": " << result.station_count << ",\n";
    out << "    \"batch_conclusions\": " << result.batch_conclusion_count << ",\n";
    out << "    \"cross_file_batches\": " << result.cross_file_batch_count << ",\n";
    out << "    \"duplicate_batch_conclusions\": " << result.duplicate_batch_conclusions << ",\n";
    out << "    \"manifest_stations\": " << result.manifest_station_count << ",\n";
    out << "    \"manifest_batch_rows\": " << result.manifest_batch_count << ",\n";
    out << "    \"matched_stations\": " << result.matched_stations << ",\n";
    out << "    \"matched_ledger_rows\": " << result.matched_ledger_rows << ",\n";
    out << "    \"anomalous_stations\": " << result.anomalous_station_count << ",\n";
    out << "    \"identity_difference\": " << result.identity_difference << "\n";
    out << "  },\n";

    out << "  \"files\": [";
    for (std::size_t i = 0; i < result.files.size(); ++i) {
        const InputFileInfo& file = result.files[i];
        if (i) out << ',';
        out << "{\"index\":" << i << ",\"name\":\"" << jsonEscape(file.name)
            << "\",\"path\":\"" << jsonEscape(file.path) << "\",\"bytes\":" << file.bytes
            << ",\"complete_records\":" << file.complete_records
            << ",\"tail_bytes\":" << file.tail_bytes << '}';
    }
    out << "],\n";

    out << "  \"stations\": [";
    for (std::size_t i = 0; i < result.stations.size(); ++i) {
        const StationReport& station = result.stations[i];
        if (i) out << ',';
        out << "{\"station_id\":" << station.station_id
            << ",\"expected_records\":" << station.expected_records
            << ",\"observed_records\":" << station.observed_records
            << ",\"manifest_batch_count\":" << station.manifest_batch_count
            << ",\"observed_batch_count\":" << station.observed_batch_count
            << ",\"zero_sectors\":" << station.zero_sectors
            << ",\"tail_fragments\":" << station.tail_fragments
            << ",\"count_match\":" << (station.count_match ? "true" : "false")
            << ",\"batch_set_match\":" << (station.batch_set_match ? "true" : "false")
            << ",\"match\":" << (station.match ? "true" : "false")
            << ",\"action_code\":\"" << jsonEscape(station.action_code) << "\"}";
    }
    out << "],\n";

    out << "  \"batches\": [";
    for (std::size_t i = 0; i < result.batches.size(); ++i) {
        const BatchReport& batch = result.batches[i];
        if (i) out << ',';
        out << "{\"station_id\":" << batch.key.station_id
            << ",\"batch_id\":" << batch.key.batch_id
            << ",\"status\":\"" << jsonEscape(batch.status) << "\""
            << ",\"action_code\":\"" << jsonEscape(batch.action_code) << "\""
            << ",\"source_file_count\":" << batch.source_file_count
            << ",\"cross_file\":" << (batch.cross_file ? "true" : "false")
            << ",\"complete_blocks\":" << batch.complete_blocks
            << ",\"accepted_records\":" << batch.accepted_records
            << ",\"zero_sectors\":" << batch.zero_sectors
            << ",\"tail_fragments\":" << batch.tail_fragments
            << ",\"observed_over_limit\":" << batch.observed_over_limit
            << ",\"expected_records\":" << batch.expected_records
            << ",\"record_delta\":" << batch.record_delta
            << ",\"record_match\":" << (batch.record_match ? "true" : "false")
            << ",\"expected_over_limit\":" << batch.expected_over_limit
            << ",\"over_limit_delta\":" << batch.over_limit_delta
            << ",\"over_limit_match\":" << (batch.over_limit_match ? "true" : "false") << '}';
    }
    out << "],\n";

    out << "  \"differences\": [";
    for (std::size_t i = 0; i < result.differences.size(); ++i) {
        const DifferenceReport& difference = result.differences[i];
        if (i) out << ',';
        out << "{\"station_id\":" << difference.station_id
            << ",\"batch_id\":" << difference.batch_id
            << ",\"issue_type\":\"" << jsonEscape(difference.issue_type) << "\""
            << ",\"expected_records\":" << difference.expected_records
            << ",\"observed_records\":" << difference.observed_records
            << ",\"record_delta\":" << difference.record_delta
            << ",\"expected_over_limit\":" << difference.expected_over_limit
            << ",\"observed_over_limit\":" << difference.observed_over_limit
            << ",\"over_limit_delta\":" << difference.over_limit_delta
            << ",\"action_code\":\"" << jsonEscape(difference.action_code) << "\""
            << ",\"recommendation\":\"" << jsonEscape(difference.recommendation) << "\"}";
    }
    out << "],\n";

    out << "  \"outputs\": [";
    for (std::size_t i = 0; i < result.outputs.size(); ++i) {
        if (i) out << ',';
        out << '"' << jsonEscape(result.outputs[i]) << '"';
    }
    out << "]\n}\n";
}

} // namespace calbatch
