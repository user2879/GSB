#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace calbatch {

struct LedgerKey {
    uint32_t station_id = 0;
    uint32_t batch_id = 0;

    bool operator<(const LedgerKey& other) const {
        if (station_id != other.station_id) return station_id < other.station_id;
        return batch_id < other.batch_id;
    }

    bool operator==(const LedgerKey& other) const {
        return station_id == other.station_id && batch_id == other.batch_id;
    }
};

struct ManifestRow {
    LedgerKey key;
    uint64_t expected_records = 0;
    uint64_t expected_over_limit = 0;
    double lower_limit = 0.0;
    double upper_limit = 100.0;
    bool has_limits = false;
    int source_line = 0;
};

struct Ledger {
    std::map<LedgerKey, ManifestRow> rows;
    std::vector<std::string> warnings;
    std::string source_path;

    uint64_t expectedStationRecords(uint32_t station_id) const;
    std::size_t stationCount() const;
};

std::vector<std::string> splitDelimitedLine(const std::string& line, char delimiter);
std::string normalizeColumnName(std::string value);
uint32_t parseIdentifier(const std::string& value, int line_number, const std::string& column);
uint64_t parseCount(const std::string& value, int line_number, const std::string& column);
double parseFiniteDouble(const std::string& value, int line_number, const std::string& column);
Ledger loadLedger(const std::string& path);

} // namespace calbatch
