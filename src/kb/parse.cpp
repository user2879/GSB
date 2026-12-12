#include "kb/parse.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace kb {

namespace {

std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::vector<std::string> splitLine(const std::string& line, char delim) {
    std::vector<std::string> out;
    std::string cur;
    std::stringstream ss(line);
    while (std::getline(ss, cur, delim)) out.push_back(trim(cur));
    if (!line.empty() && line.back() == delim) out.push_back("");
    return out;
}

char detectDelim(const std::string& line) {
    if (line.find('\t') != std::string::npos) return '\t';
    if (line.find('|') != std::string::npos) return '|';
    return ',';
}

Unit parseUnit(const std::string& token) {
    std::string u;
    u.reserve(token.size());
    for (char c : token) u.push_back(static_cast<char>(std::tolower(c)));
    if (u == "ka/m" || u == "kam" || u == "ka_m") return Unit::KAm;
    if (u == "oe" || u == "oersted" || u == "oersted") return Unit::Oe;
    throw std::runtime_error("unknown unit token: " + token);
}

std::vector<std::string> readLines(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open input file: " + path);
    std::vector<std::string> lines;
    std::string line;
    long lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        lines.push_back(line);
        (void)lineNo;
    }
    return lines;
}

}  // namespace

std::string makeComboKey(const std::string& station, const std::string& grade) {
    return station + "|" + grade;
}

std::string makePairKey(const std::string& s1, const std::string& g1,
                        const std::string& s2, const std::string& g2) {
    return makeComboKey(s1, g1) + "<->" + makeComboKey(s2, g2);
}

std::vector<SaggarRecord> parseRecords(const std::string& path) {
    auto lines = readLines(path);
    if (lines.empty()) throw std::runtime_error("empty record file: " + path);
    char delim = detectDelim(lines[0]);
    std::vector<std::string> header = splitLine(lines[0], delim);
    std::vector<std::string> want = {"station", "grade", "load_kg", "batch",
                                     "saggar_id", "hc", "unit"};
    if (header.size() < want.size())
        throw std::runtime_error("bad record header in: " + path);
    for (size_t i = 0; i < want.size(); ++i) {
        std::string h = header[i];
        std::transform(h.begin(), h.end(), h.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        if (h != want[i])
            throw std::runtime_error("unexpected record header column " +
                                     std::to_string(i) + ": " + header[i]);
    }
    std::vector<SaggarRecord> records;
    for (size_t li = 1; li < lines.size(); ++li) {
        auto tok = splitLine(lines[li], delim);
        if (tok.size() < want.size())
            throw std::runtime_error("bad record line " + std::to_string(li + 1));
        SaggarRecord r;
        r.lineNo = static_cast<long>(li + 1);
        r.station = tok[0];
        r.grade = tok[1];
        r.loadKg = std::stod(tok[2]);
        r.batch = tok[3];
        r.saggarId = tok[4];
        r.hcRaw = std::stod(tok[5]);
        r.unit = parseUnit(tok[6]);
        records.push_back(std::move(r));
    }
    return records;
}

LabFile parseLabFile(const std::string& path) {
    auto lines = readLines(path);
    LabFile lab;
    enum class Section { None, Combo, Global, Pair, Resample, WeightSummary }
        section = Section::None;
    for (const auto& raw : lines) {
        std::string line = trim(raw);
        // 节切换
        if (line.rfind("SECTION=", 0) == 0) {
            std::string val = trim(line.substr(8));
            if (val == "COMBO") section = Section::Combo;
            else if (val == "GLOBAL") section = Section::Global;
            else if (val == "PAIR") section = Section::Pair;
            else if (val == "RESAMPLE") section = Section::Resample;
            else if (val == "WEIGHT_SUMMARY") section = Section::WeightSummary;
            else section = Section::None;
            continue;
        }
        if (section == Section::Resample || section == Section::WeightSummary ||
            section == Section::None)
            continue;
        if (section == Section::Global) {
            auto pos = line.find('=');
            if (pos == std::string::npos) continue;
            std::string key = trim(line.substr(0, pos));
            std::string val = trim(line.substr(pos + 1));
            if (key == "n") lab.global.n = std::stoi(val);
            else if (key == "center") lab.global.center = std::stod(val);
            else if (key == "width") lab.global.width = std::stod(val);
            else if (key == "weight") lab.global.weight = std::stod(val);
            continue;
        }
        char delim = detectDelim(line);
        auto tok = splitLine(line, delim);
        if (section == Section::Combo) {
            if (tok.size() < 6 || tok[0] == "station" ||
                tok[2] == "status")
                continue;
            LabEntry e;
            e.station = tok[0];
            e.grade = tok[1];
            if (!parseStatus(tok[2], e.status))
                throw std::runtime_error("bad lab status: " + tok[2]);
            if (tok.size() >= 9) {
                // 复核报告 COMBO 节 11 列：
                // station|grade|status|reason|n|center|half_width|width|weight|...
                if (tok[3] == "reason" || tok[4] == "n") continue;  // 表头
                e.n = std::stoi(tok[4]);
                e.center = tok[5] == "NA"
                               ? std::numeric_limits<double>::quiet_NaN()
                               : std::stod(tok[5]);
                e.width = tok[7] == "NA" ? 0.0 : std::stod(tok[7]);
                e.weight = std::stod(tok[8]);
            } else {
                // 核定清单 7 列：station|grade|status|n|center|width|weight
                if (tok[3] == "n" || tok[4] == "center") continue;  // 表头
                e.n = std::stoi(tok[3]);
                e.center = tok[4] == "NA"
                               ? std::numeric_limits<double>::quiet_NaN()
                               : std::stod(tok[4]);
                e.width = tok[5] == "NA" ? 0.0 : std::stod(tok[5]);
                e.weight = tok.size() > 6 ? std::stod(tok[6]) : 0.0;
            }
            lab.combos.push_back(std::move(e));
        } else if (section == Section::Pair) {
            // 相邻对键内部含 '|'，按最后一个分隔符拆 key/verdict
            auto pos = line.find_last_of(delim);
            if (pos == std::string::npos) continue;
            std::string key = trim(line.substr(0, pos));
            std::string v = trim(line.substr(pos + 1));
            if (key == "pair" || v == "distinguishable") continue;
            bool verdict =
                (v == "1" || v == "yes" || v == "YES" || v == "true");
            lab.pairVerdicts.emplace(key, verdict);
        }
    }
    std::sort(lab.combos.begin(), lab.combos.end(),
              [](const LabEntry& a, const LabEntry& b) {
                  if (a.station != b.station) return a.station < b.station;
                  return a.grade < b.grade;
              });
    return lab;
}

std::vector<std::pair<std::string, std::string>> parseRoster(
    const std::string& path) {
    auto lines = readLines(path);
    std::vector<std::pair<std::string, std::string>> roster;
    for (const auto& line : lines) {
        char delim = detectDelim(line);
        auto tok = splitLine(line, delim);
        if (tok.size() < 2) continue;
        if (tok[0] == "station" && tok[1] == "grade") continue;
        roster.emplace_back(tok[0], tok[1]);
    }
    std::sort(roster.begin(), roster.end());
    roster.erase(std::unique(roster.begin(), roster.end()), roster.end());
    return roster;
}

}  // namespace kb
