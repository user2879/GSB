#include "calbatch/archive.hpp"

#include "calbatch/format.hpp"
#include "calbatch/output.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>

namespace calbatch {

namespace fs = std::filesystem;

namespace {

std::string lowerExtension(const std::string& path) {
    std::string extension = fs::path(path).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return extension;
}

std::vector<std::string> discoverInputs(const std::vector<std::string>& requested) {
    std::vector<fs::path> paths;
    for (const std::string& raw : requested) {
        fs::path path(raw);
        std::error_code error;
        if (!fs::exists(path, error)) {
            throw std::runtime_error("输入路径不存在: " + raw);
        }
        if (fs::is_directory(path, error)) {
            for (const fs::directory_entry& entry : fs::directory_iterator(path, error)) {
                if (!entry.is_regular_file()) continue;
                const std::string extension = lowerExtension(entry.path().string());
                if (extension == ".bin" || extension == ".dat") {
                    paths.push_back(entry.path());
                }
            }
        } else if (fs::is_regular_file(path, error)) {
            paths.push_back(path);
        } else {
            throw std::runtime_error("输入路径不是普通文件或目录: " + raw);
        }
    }

    std::sort(paths.begin(), paths.end(), [](const fs::path& left, const fs::path& right) {
        return left.string() < right.string();
    });

    std::vector<std::string> result;
    std::set<std::string> seen;
    for (const fs::path& path : paths) {
        std::error_code error;
        std::string canonical = fs::weakly_canonical(path, error).string();
        if (!seen.insert(canonical).second) continue;
        result.push_back(path.string());
    }
    if (result.empty()) {
        throw std::runtime_error("没有发现 .bin/.dat 批文件");
    }
    return result;
}

void classifyBatch(BatchReport& batch) {
    if (!batch.in_manifest) {
        batch.status = "UNREGISTERED_BATCH";
        batch.action_code = "REQUEST_REGISTRATION_OR_FULL_UPLOAD";
        batch.recommendation = "该站批未出现在实验室登记清单中；请站端核对批次登记并补传整批原始记录，归档结论暂按实收独立列示。";
        return;
    }

    const bool count_issue = !batch.record_match;
    const bool over_limit_issue = !batch.over_limit_match;
    if (!count_issue && !over_limit_issue) {
        batch.status = batch.zero_sectors > 0 || batch.tail_fragments > 0
                           ? "MATCH_WITH_EXCLUDED_STRUCTURED_CONTENT"
                           : "MATCH";
        batch.action_code = "ARCHIVE_OK";
        batch.recommendation = "条数与超限计数均与登记清单一致；半条/全零内容已隔离，不计入采信条数。";
        return;
    }

    if (count_issue) {
        const int64_t shortfall =
            static_cast<int64_t>(batch.expected_records) - static_cast<int64_t>(batch.accepted_records);
        if (shortfall > 0 && batch.tail_fragments > 0 &&
            static_cast<uint64_t>(shortfall) == batch.tail_fragments) {
            batch.status = "TAIL_TRUNCATION_COUNT_MISMATCH";
            batch.action_code = "REPAIR_FILE_TAIL_ONLY";
            batch.recommendation =
                "完整记录少 " + std::to_string(shortfall) + " 条，且恰好有同站批的尾部半条证据；"
                "只需修补或重传对应文件尾部的不完整 64 B 片段，不需要站端补传整批。";
            return;
        }
        if (batch.accepted_records == 0 && batch.expected_records > 0) {
            batch.status = "MISSING_BATCH";
            batch.action_code = "REQUEST_FULL_BATCH_RETRANSMISSION";
            batch.recommendation =
                "登记站批没有任何可采信完整记录，现有尾部碎片不能解释整批缺额；应要求站端补传整批。";
            return;
        }
        batch.status = shortfall > 0 ? "RECORD_COUNT_SHORTAGE" : "EXTRA_RECORDS";
        batch.action_code = "REQUEST_FULL_BATCH_RETRANSMISSION";
        batch.recommendation =
            shortfall > 0
                ? "实收完整条数与登记不符，且差异不能由已分类尾部半条完全解释；应要求站端补传整批并核对切分文件。"
                : "实收完整条数多于登记清单；应要求站端核对批次范围并整批补传或更新登记。";
        return;
    }

    batch.status = "OVERLIMIT_COUNT_MISMATCH";
    batch.action_code = "RECHECK_LIMITS_AND_RESEND_BATCH";
    batch.recommendation =
        "条数一致但逐批次超限计数与清单不一致；应回传该批原始测量记录并按同一上下限口径复核，必要时要求站端整批重传。";
}

} // namespace

ArchiveResult ArchiveEngine::run(const ArchiveOptions& options) {
    if (options.chunk_size == 0) throw std::runtime_error("读取粒度不能为 0");
    if (options.manifest_path.empty()) throw std::runtime_error("必须提供登记清单路径");
    if (options.output_dir.empty()) throw std::runtime_error("必须提供输出目录");

    fs::create_directories(options.output_dir);
    const auto started = std::chrono::steady_clock::now();

    Ledger ledger = loadLedger(options.manifest_path);
    std::vector<std::string> input_paths = discoverInputs(options.inputs);

    ArchiveResult result;
    result.output_dir = options.output_dir;
    result.manifest_station_count = ledger.stationCount();
    result.manifest_batch_count = ledger.rows.size();

    ClassificationSink classifications(options.output_dir);
    std::map<LedgerKey, BatchReport> mutable_batches;

    for (uint32_t file_index = 0; file_index < input_paths.size(); ++file_index) {
        const std::string& path = input_paths[file_index];
        InputFileInfo file_info;
        file_info.path = path;
        file_info.name = fs::path(path).filename().string();

        int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            throw std::runtime_error("无法打开批文件 " + path + ": " + std::strerror(errno));
        }

        struct stat file_stat{};
        if (::fstat(fd, &file_stat) != 0) {
            const int error = errno;
            ::close(fd);
            throw std::runtime_error("无法读取文件状态 " + path + ": " + std::strerror(error));
        }
        file_info.bytes = static_cast<uint64_t>(file_stat.st_size);
        result.total_input_bytes += file_info.bytes;

        (void)::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);

        std::vector<uint8_t> buffer(options.chunk_size);
        RecordFramer framer;
        uint64_t read_offset = 0;

        auto process_record = [&](const uint8_t* record_bytes, uint64_t record_offset) {
            ++file_info.complete_records;
            ++result.complete_blocks;

            const RecordView record = decodeRecord(record_bytes);
            const LedgerKey key{record.station_id, record.batch_id};
            BatchReport& batch = mutable_batches[key];
            batch.key = key;
            batch.observed = true;
            batch.complete_blocks += 1;
            batch.file_mask |= (uint64_t(1) << file_index);

            ClassificationEntry entry;
            entry.file_index = file_index;
            entry.file_name = file_info.name;
            entry.record_start = record_offset;
            entry.record_end = record_offset + kRecordSize;
            entry.start_offset = record_offset;
            entry.end_offset = record_offset + kRecordSize;
            entry.has_station = true;
            entry.has_batch = true;
            entry.station_id = record.station_id;
            entry.batch_id = record.batch_id;

            if (record.zero_measurements) {
                ++batch.zero_sectors;
                ++result.zero_sectors;
                entry.kind = "ZERO_MEASUREMENT_SECTOR";
                entry.admissible = "false";
                entry.content_start = record_offset + kMeasurementOffset;
                entry.content_end = record_offset + kRecordSize;
                entry.detail = "measurement bytes 24..63 are all zero; sector is inadmissible";
                classifications.write(entry);
                return;
            }

            if (!record.magic_ok || record.sample_count == 0 || record.sample_count > kMeasurementCount) {
                ++batch.malformed_records;
                ++result.malformed_records;
                entry.kind = "MALFORMED_RECORD";
                entry.admissible = "false";
                entry.detail = "bad CAL6 magic or unsupported sample count";
                classifications.write(entry);
                return;
            }

            ++batch.accepted_records;
            ++result.accepted_records;

            const auto manifest_it = ledger.rows.find(key);
            if (manifest_it != ledger.rows.end() && manifest_it->second.has_limits) {
                batch.has_limits = true;
                batch.lower_limit = manifest_it->second.lower_limit;
                batch.upper_limit = manifest_it->second.upper_limit;
                bool over_limit = false;
                for (uint16_t channel = 0; channel < record.sample_count; ++channel) {
                    const double value = record.measurements[channel];
                    if (std::isfinite(value) &&
                        (value < batch.lower_limit || value > batch.upper_limit)) {
                        over_limit = true;
                        break;
                    }
                }
                if (over_limit) ++batch.observed_over_limit;
            }
        };

        while (true) {
            ssize_t read_count = ::read(fd, buffer.data(), buffer.size());
            if (read_count < 0) {
                if (errno == EINTR) continue;
                const int error = errno;
                ::close(fd);
                throw std::runtime_error("读取批文件失败 " + path + ": " + std::strerror(error));
            }
            if (read_count == 0) break;

            framer.feed(buffer.data(), static_cast<std::size_t>(read_count), read_offset,
                        process_record);
            read_offset += static_cast<uint64_t>(read_count);
        }

        if (framer.pendingLength() > 0) {
            const std::size_t tail_length = framer.pendingLength();
            const uint64_t tail_start = framer.pendingStart();
            const uint8_t* tail_bytes = framer.pendingData();

            file_info.tail_bytes = static_cast<uint64_t>(tail_length);
            result.tail_fragments += 1;

            ClassificationEntry entry;
            entry.kind = "TRUNCATED_TAIL_RECORD";
            entry.admissible = "false";
            entry.file_index = file_index;
            entry.file_name = file_info.name;
            entry.start_offset = tail_start;
            entry.end_offset = tail_start + tail_length;
            entry.record_start = tail_start;
            entry.record_end = tail_start + tail_length;
            entry.detail = "file tail contains " + std::to_string(tail_length) +
                           " of 64 bytes; missing " + std::to_string(kRecordSize - tail_length) + " bytes";

            if (tail_length >= 4 && magicMatches(tail_bytes)) entry.detail += "; CAL6 prefix valid";
            if (tail_length >= 8) {
                entry.has_station = true;
                entry.station_id = loadU32LE(tail_bytes + 4);
            }
            if (tail_length >= 12) {
                entry.has_batch = true;
                entry.batch_id = loadU32LE(tail_bytes + 8);
            }
            classifications.write(entry);

            if (entry.has_batch) {
                const LedgerKey key{entry.station_id, entry.batch_id};
                BatchReport& batch = mutable_batches[key];
                batch.key = key;
                batch.observed = true;
                batch.tail_fragments += 1;
                batch.file_mask |= (uint64_t(1) << file_index);
            }
        }

        if (::close(fd) != 0) {
            throw std::runtime_error("关闭批文件失败 " + path);
        }
        result.files.push_back(std::move(file_info));
    }
    classifications.close();

    std::set<LedgerKey> all_keys;
    for (const auto& entry : ledger.rows) all_keys.insert(entry.first);
    for (const auto& entry : mutable_batches) all_keys.insert(entry.first);

    std::vector<BatchReport> batches;
    batches.reserve(all_keys.size());
    for (const LedgerKey& key : all_keys) {
        BatchReport batch;
        batch.key = key;

        auto observed_it = mutable_batches.find(key);
        if (observed_it != mutable_batches.end()) {
            batch = observed_it->second;
            batch.key = key;
        }

        auto manifest_it = ledger.rows.find(key);
        if (manifest_it != ledger.rows.end()) {
            batch.in_manifest = true;
            batch.expected_records = manifest_it->second.expected_records;
            batch.expected_over_limit = manifest_it->second.expected_over_limit;
            batch.has_limits = manifest_it->second.has_limits;
            batch.lower_limit = manifest_it->second.lower_limit;
            batch.upper_limit = manifest_it->second.upper_limit;
        }

        for (uint32_t file_index = 0; file_index < result.files.size(); ++file_index) {
            if ((batch.file_mask & (uint64_t(1) << file_index)) != 0) {
                batch.source_files.push_back(result.files[file_index].name);
            }
        }
        batch.source_file_count = static_cast<int>(batch.source_files.size());
        batch.cross_file = batch.source_file_count >= 2;
        if (batch.cross_file) ++result.cross_file_batch_count;

        batch.record_delta =
            static_cast<int64_t>(batch.accepted_records) - static_cast<int64_t>(batch.expected_records);
        batch.over_limit_delta =
            static_cast<int64_t>(batch.observed_over_limit) -
            static_cast<int64_t>(batch.expected_over_limit);
        batch.record_match = batch.in_manifest && batch.accepted_records == batch.expected_records;
        batch.over_limit_match =
            batch.in_manifest && batch.observed_over_limit == batch.expected_over_limit;

        classifyBatch(batch);
        batches.push_back(std::move(batch));
    }
    result.batches = std::move(batches);
    result.batch_conclusion_count = result.batches.size();

    struct StationAccumulator {
        StationReport report;
        std::set<uint32_t> manifest_batches;
        std::set<uint32_t> observed_batches;
        bool has_tail_anomaly = false;
        bool has_full_action = false;
        bool has_recheck_action = false;
        bool has_other_issue = false;
    };
    std::map<uint32_t, StationAccumulator> station_accumulators;
    std::set<uint32_t> anomalous_stations;

    for (const BatchReport& batch : result.batches) {
        StationAccumulator& station = station_accumulators[batch.key.station_id];
        station.report.station_id = batch.key.station_id;
        station.report.in_manifest |= batch.in_manifest;
        station.report.observed |= batch.observed;
        station.report.expected_records += batch.expected_records;
        station.report.observed_records += batch.accepted_records;
        station.report.zero_sectors += batch.zero_sectors;
        station.report.tail_fragments += batch.tail_fragments;
        if (batch.in_manifest) {
            station.report.manifest_batch_count += 1;
            station.manifest_batches.insert(batch.key.batch_id);
        }
        if (batch.observed) {
            station.report.observed_batch_count += 1;
            station.observed_batches.insert(batch.key.batch_id);
        }

        const bool batch_has_difference =
            !batch.in_manifest || !batch.record_match || !batch.over_limit_match;
        if (batch_has_difference) {
            anomalous_stations.insert(batch.key.station_id);
            DifferenceReport difference;
            difference.scope = "STATION_BATCH";
            difference.station_id = batch.key.station_id;
            difference.batch_id = batch.key.batch_id;
            difference.expected_records = batch.expected_records;
            difference.observed_records = batch.accepted_records;
            difference.record_delta = batch.record_delta;
            difference.expected_over_limit = batch.expected_over_limit;
            difference.observed_over_limit = batch.observed_over_limit;
            difference.over_limit_delta = batch.over_limit_delta;
            difference.action_code = batch.action_code;
            difference.recommendation = batch.recommendation;

            std::string issue = batch.status;
            if (!batch.in_manifest) issue = "UNREGISTERED_BATCH";
            difference.issue_type = issue;

            std::ostringstream evidence;
            evidence << "source_files=";
            for (std::size_t i = 0; i < batch.source_files.size(); ++i) {
                if (i) evidence << '|';
                evidence << batch.source_files[i];
            }
            evidence << "; complete_blocks=" << batch.complete_blocks
                     << "; accepted=" << batch.accepted_records
                     << "; zero_sectors=" << batch.zero_sectors
                     << "; tail_fragments=" << batch.tail_fragments
                     << "; offsets=classifications.jsonl";
            difference.evidence = evidence.str();
            result.differences.push_back(std::move(difference));

            if (batch.action_code == "REPAIR_FILE_TAIL_ONLY") {
                station.has_tail_anomaly = true;
            } else if (batch.action_code == "REQUEST_FULL_BATCH_RETRANSMISSION" ||
                       batch.action_code == "REQUEST_REGISTRATION_OR_FULL_UPLOAD") {
                station.has_full_action = true;
            } else if (batch.action_code == "RECHECK_LIMITS_AND_RESEND_BATCH") {
                station.has_recheck_action = true;
            } else {
                station.has_other_issue = true;
            }
        }
    }

    for (auto& entry : station_accumulators) {
        StationReport& station = entry.second.report;
        station.count_match = station.expected_records == station.observed_records;
        station.batch_set_match = entry.second.manifest_batches == entry.second.observed_batches;
        station.match = station.count_match && station.batch_set_match;
        if (station.match) ++result.matched_stations;

        if (anomalous_stations.count(station.station_id) == 0) {
            station.action_code = "ALL_MATCH";
            station.recommendation = "逐站合计与该站各批次实收之和一致，登记条数和批次集合均吻合。";
        } else if (entry.second.has_full_action) {
            station.action_code = "REQUEST_FULL_BATCH_RETRANSMISSION";
            station.recommendation = "该站存在整批缺传、未登记站批或不能由文件尾部半条解释的条数差异；要求站端补传对应整批后重新归档。";
        } else if (entry.second.has_tail_anomaly &&
                   !entry.second.has_recheck_action && !entry.second.has_other_issue) {
            station.action_code = "REPAIR_FILE_TAIL_ONLY";
            station.recommendation = "该站差异仅来自可定位的文件尾部半条记录；只修补或重传尾部片段即可，无需补传整批。";
        } else {
            station.action_code = "RECONCILE_REGISTRATION";
            station.recommendation = "该站条数一致但存在逐批次超限计数或其他口径差异；按 differences.tsv 逐批核对限值与原始测量，必要时回传对应批次复核。";
        }
        result.stations.push_back(std::move(station));
    }

    uint64_t station_sum = 0;
    for (const StationReport& station : result.stations) station_sum += station.observed_records;
    result.identity_difference =
        station_sum >= result.accepted_records ? station_sum - result.accepted_records
                                              : result.accepted_records - station_sum;
    result.station_count = result.stations.size();
    result.matched_ledger_rows = 0;
    for (const BatchReport& batch : result.batches) {
        if (batch.in_manifest && batch.record_match && batch.over_limit_match) {
            ++result.matched_ledger_rows;
        }
    }
    result.anomalous_station_count = static_cast<uint64_t>(anomalous_stations.size());
    result.duplicate_batch_conclusions = 0;

    result.outputs = {
        "summary.json",
        "archive_report.txt",
        "station_summary.tsv",
        "batch_summary.tsv",
        "differences.tsv",
        "classifications.tsv",
        "classifications.jsonl"
    };

    writeStationSummary(options.output_dir + "/station_summary.tsv", result);
    writeBatchSummary(options.output_dir + "/batch_summary.tsv", result);
    writeDifferences(options.output_dir + "/differences.tsv", result);

    const auto before_report = std::chrono::steady_clock::now();
    result.elapsed_seconds =
        std::chrono::duration<double>(before_report - started).count();
    result.peak_rss_kib = peakRssKib();
    if (result.elapsed_seconds <= 22.0 && result.peak_rss_kib <= 128ull * 1024ull) {
        result.selected_performance_band = "A_FAST_22S_128MIB";
    } else if (result.elapsed_seconds <= 38.0 && result.peak_rss_kib <= 72ull * 1024ull) {
        result.selected_performance_band = "B_LOW_MEM_38S_72MIB";
    } else {
        result.selected_performance_band = "NONE";
    }

    writeArchiveReport(options.output_dir + "/archive_report.txt", result);
    writeSummaryJson(options.output_dir + "/summary.json", result);
    return result;
}

} // namespace calbatch
