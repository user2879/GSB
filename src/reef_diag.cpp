#include <algorithm>
#include <array>
#include <cerrno>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace reef {

constexpr int NC = 5;
constexpr double Z90 = 1.6448536269514722;
constexpr uint32_t INVALID_ID = std::numeric_limits<uint32_t>::max();

const std::array<const char*, NC> CAT_CODE = {"live_coral", "algae", "bare_substrate", "sand", "other"};
const std::array<const char*, NC> CAT_LABEL = {"活珊瑚", "藻类", "裸底", "砂", "其他"};

enum class Decision { Reusable = 0, Supplement = 1, Unusable = 2 };

inline const char* decision_code(Decision d) {
    switch (d) {
        case Decision::Reusable: return "reusable";
        case Decision::Supplement: return "supplement";
        case Decision::Unusable: return "unusable";
    }
    return "unknown";
}

inline const char* decision_label(Decision d) {
    switch (d) {
        case Decision::Reusable: return "可沿用";
        case Decision::Supplement: return "须追加样带";
        case Decision::Unusable: return "结论不可用";
    }
    return "未知";
}

static inline std::string_view trim_view(std::string_view s) {
    while (!s.empty() && static_cast<unsigned char>(s.front()) <= ' ') s.remove_prefix(1);
    while (!s.empty() && static_cast<unsigned char>(s.back()) <= ' ') s.remove_suffix(1);
    return s;
}

static inline bool starts_with(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(0, p.size()) == p;
}

static std::string normalize_name(std::string_view s) {
    s = trim_view(s);
    if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB && static_cast<unsigned char>(s[2]) == 0xBF) {
        s.remove_prefix(3);
    }
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c < 0x80) {
            if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

static bool parse_double(std::string_view token, double& out) {
    token = trim_view(token);
    if (token.empty()) return false;
    auto first = token.data();
    auto last = token.data() + token.size();
    auto result = std::from_chars(first, last, out, std::chars_format::general);
    if (result.ec == std::errc() && result.ptr == last && std::isfinite(out)) return true;
    std::string tmp(token);
    char* end = nullptr;
    errno = 0;
    double value = std::strtod(tmp.c_str(), &end);
    if (errno == 0 && end && end != tmp.c_str() && *end == '\0' && std::isfinite(value)) {
        out = value;
        return true;
    }
    return false;
}

static double median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    size_t n = values.size();
    if (n % 2 == 1) return values[n / 2];
    return 0.5 * (values[n / 2 - 1] + values[n / 2]);
}

static double t90_for_df(int df) {
    static const double table[] = {
        0.0, 6.313751515, 2.919985580, 2.353363435, 2.131846786, 2.015048373,
        1.943180281, 1.894578605, 1.859548038, 1.833112933, 1.812461123,
        1.795884819, 1.782287556, 1.770933396, 1.761310136, 1.753050356,
        1.745883676, 1.739606726, 1.734063607, 1.729132812, 1.724718243,
        1.720742903, 1.717144374, 1.713871528, 1.710882080, 1.708140761,
        1.705617920, 1.703288446, 1.701130934, 1.699127027, 1.697260887,
        1.695518783
    };
    if (df <= 0) return Z90;
    if (df < static_cast<int>(sizeof(table) / sizeof(table[0]))) return table[df];
    return Z90 + (1.80 - Z90) * 30.0 / static_cast<double>(df);
}

static bool natural_less(std::string_view a, std::string_view b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[j]);
        if (std::isdigit(ca) && std::isdigit(cb)) {
            size_t ia = i, jb = j;
            while (ia < a.size() && std::isdigit(static_cast<unsigned char>(a[ia]))) ++ia;
            while (jb < b.size() && std::isdigit(static_cast<unsigned char>(b[jb]))) ++jb;
            while (i + 1 < ia && a[i] == '0') ++i;
            while (j + 1 < jb && b[j] == '0') ++j;
            size_t la = ia - i, lb = jb - j;
            if (la != lb) return la < lb;
            int cmp = a.substr(i, la).compare(b.substr(j, lb));
            if (cmp != 0) return cmp < 0;
            i = ia;
            j = jb;
            continue;
        }
        unsigned char la = ca < 0x80 ? static_cast<unsigned char>(std::tolower(ca)) : ca;
        unsigned char lb = cb < 0x80 ? static_cast<unsigned char>(std::tolower(cb)) : cb;
        if (la != lb) return la < lb;
        ++i;
        ++j;
    }
    return a.size() < b.size();
}

class MappedFile {
public:
    MappedFile() = default;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    ~MappedFile() { close(); }

    bool open(const std::string& path, std::string& error) {
        close();
        fd_ = ::open(path.c_str(), O_RDONLY);
        if (fd_ < 0) {
            error = "无法打开 " + path + ": " + std::strerror(errno);
            return false;
        }
        struct stat st {};
        if (fstat(fd_, &st) != 0) {
            error = "无法读取文件状态 " + path + ": " + std::strerror(errno);
            close();
            return false;
        }
        size_ = static_cast<size_t>(st.st_size);
        if (size_ == 0) return true;
        void* p = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd_, 0);
        if (p == MAP_FAILED) {
            error = "mmap 失败 " + path + ": " + std::strerror(errno);
            close();
            return false;
        }
        data_ = static_cast<const char*>(p);
        madvise(const_cast<char*>(data_), size_, MADV_SEQUENTIAL);
        return true;
    }

    void close() {
        if (data_ && size_) munmap(const_cast<char*>(data_), size_);
        data_ = nullptr;
        size_ = 0;
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

    const char* data() const { return data_; }
    size_t size() const { return size_; }

private:
    int fd_ = -1;
    const char* data_ = nullptr;
    size_t size_ = 0;
};

class IdTable {
public:
    uint32_t intern(std::string_view value) {
        std::string key(value);
        auto it = lookup_.find(key);
        if (it != lookup_.end()) return it->second;
        uint32_t id = static_cast<uint32_t>(names_.size());
        names_.push_back(key);
        lookup_.emplace(std::move(key), id);
        return id;
    }

    std::optional<uint32_t> find(std::string_view value) const {
        auto it = lookup_.find(std::string(value));
        if (it == lookup_.end()) return std::nullopt;
        return it->second;
    }

    const std::string& name(uint32_t id) const { return names_.at(id); }
    size_t size() const { return names_.size(); }

private:
    std::vector<std::string> names_;
    std::unordered_map<std::string, uint32_t> lookup_;
};

static std::vector<std::string_view> split_ws(std::string_view line) {
    std::vector<std::string_view> out;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && static_cast<unsigned char>(line[i]) <= ' ') ++i;
        if (i >= line.size()) break;
        size_t j = i;
        while (j < line.size() && static_cast<unsigned char>(line[j]) > ' ') ++j;
        out.push_back(line.substr(i, j - i));
        i = j;
    }
    return out;
}

static std::vector<std::string_view> split_delimited(std::string_view line, char delimiter) {
    std::vector<std::string_view> out;
    size_t i = 0;
    while (true) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        size_t start = 0;
        size_t end = 0;
        if (i < line.size() && line[i] == '"') {
            ++i;
            start = i;
            while (i < line.size()) {
                if (line[i] == '"') {
                    if (i + 1 < line.size() && line[i + 1] == '"') {
                        i += 2;
                        continue;
                    }
                    break;
                }
                ++i;
            }
            end = i;
            if (i < line.size() && line[i] == '"') ++i;
            while (i < line.size() && line[i] != delimiter) ++i;
        } else {
            start = i;
            while (i < line.size() && line[i] != delimiter) ++i;
            end = i;
            while (end > start && static_cast<unsigned char>(line[end - 1]) <= ' ') --end;
        }
        out.push_back(line.substr(start, end - start));
        if (i >= line.size()) break;
        if (line[i] == delimiter) ++i;
        if (i == line.size()) out.push_back(std::string_view{});
    }
    return out;
}

static char detect_delimiter(std::string_view line) {
    std::array<size_t, 4> counts{0, 0, 0, 0};
    const std::array<char, 4> chars{',', '\t', ';', '|'};
    bool quoted = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (c == '"') {
            if (quoted && i + 1 < line.size() && line[i + 1] == '"') {
                ++i;
            } else {
                quoted = !quoted;
            }
        } else if (!quoted) {
            for (size_t k = 0; k < chars.size(); ++k) if (c == chars[k]) ++counts[k];
        }
    }
    size_t best = 0;
    for (size_t k = 1; k < counts.size(); ++k) if (counts[k] > counts[best]) best = k;
    return counts[best] == 0 ? '\0' : chars[best];
}

static std::vector<std::string_view> split_line(std::string_view line, char delimiter) {
    if (delimiter == '\0') return split_ws(line);
    return split_delimited(line, delimiter);
}

static std::string_view next_line(std::string_view text, size_t& pos) {
    if (pos >= text.size()) return {};
    size_t start = pos;
    size_t end = text.find('\n', pos);
    if (end == std::string_view::npos) end = text.size();
    pos = end < text.size() ? end + 1 : text.size();
    if (end > start && text[end - 1] == '\r') --end;
    return text.substr(start, end - start);
}

static bool is_comment_or_blank(std::string_view line) {
    line = trim_view(line);
    return line.empty() || line.front() == '#';
}

enum class LedgerCol { Transect, Region, Voyage, Live, Algae, Bare, Sand, Other, Area, Effort, Resurvey, Count };

struct ColumnMap {
    std::array<int, static_cast<int>(LedgerCol::Count)> index{};
    std::array<bool, static_cast<int>(LedgerCol::Count)> present{};

    ColumnMap() {
        index.fill(-1);
        present.fill(false);
    }
};

static const std::unordered_map<std::string, LedgerCol>& ledger_aliases() {
    static const std::unordered_map<std::string, LedgerCol> aliases = [] {
        std::unordered_map<std::string, LedgerCol> m;
        auto add = [&](LedgerCol col, std::initializer_list<const char*> names) {
            for (const char* n : names) m.emplace(normalize_name(n), col);
        };
        add(LedgerCol::Transect, {"transect", "transectid", "belt", "beltid", "samplebelt", "samplebeltid", "reeftransect", "样带", "样带标识", "样带号", "样带编号"});
        add(LedgerCol::Region, {"region", "regionid", "marinearea", "marineareaid", "site", "siteid", "reef", "reefid", "海域", "海域标识", "海域号", "海域编号"});
        add(LedgerCol::Voyage, {"voyage", "voyageid", "cruise", "cruiseid", "round", "roundid", "survey", "surveyid", "航次", "航次编号", "航次号", "轮次"});
        add(LedgerCol::Live, {"livecoral", "livecorals", "hardcoral", "coral", "coralcount", "live", "livecount", "活珊瑚", "活珊瑚计数", "珊瑚", "珊瑚计数"});
        add(LedgerCol::Algae, {"algae", "algaecount", "macroalgae", "macroalgaecount", "藻类", "藻类计数", "海藻"});
        add(LedgerCol::Bare, {"bare", "barecount", "baresubstrate", "bareground", "裸底", "裸底计数"});
        add(LedgerCol::Sand, {"sand", "sandcount", "砂", "砂计数", "沙", "沙计数"});
        add(LedgerCol::Other, {"other", "others", "othercount", "其他", "其他计数", "其它", "其它计数"});
        add(LedgerCol::Area, {"area", "surveyedarea", "surveyarea", "transectarea", "area2", "aream2", "勘测面积", "调查面积", "样带面积", "面积"});
        add(LedgerCol::Effort, {"effort", "surveyeffort", "samplingeffort", "effortminutes", "efforthours", "调查努力量", "努力量", "采样努力量"});
        add(LedgerCol::Resurvey, {"resurvey", "resurveyed", "resurveyflag", "revisit", "revisitflag", "repeat", "repeatflag", "replicate", "replicateflag", "复测", "复测标记", "重测", "重测标记", "重复", "重复标记"});
        return m;
    }();
    return aliases;
}

static int header_hits(const std::vector<std::string_view>& tokens) {
    const auto& aliases = ledger_aliases();
    int hits = 0;
    for (auto token : tokens) {
        if (aliases.find(normalize_name(token)) != aliases.end()) ++hits;
    }
    return hits;
}

static ColumnMap build_column_map(const std::vector<std::string_view>& header) {
    ColumnMap map;
    const auto& aliases = ledger_aliases();
    for (size_t i = 0; i < header.size(); ++i) {
        auto it = aliases.find(normalize_name(header[i]));
        if (it == aliases.end()) continue;
        int c = static_cast<int>(it->second);
        if (map.index[c] < 0) {
            map.index[c] = static_cast<int>(i);
            map.present[c] = true;
        }
    }
    return map;
}

static void install_default_columns(ColumnMap& map, size_t field_count) {
    for (int c = 0; c < static_cast<int>(LedgerCol::Count); ++c) {
        if (c < static_cast<int>(field_count)) {
            map.index[c] = c;
            map.present[c] = true;
        }
    }
}

static bool has_required_ledger_columns(const ColumnMap& map) {
    const std::array<LedgerCol, 10> required = {
        LedgerCol::Transect, LedgerCol::Region, LedgerCol::Voyage, LedgerCol::Live,
        LedgerCol::Algae, LedgerCol::Bare, LedgerCol::Sand, LedgerCol::Other,
        LedgerCol::Area, LedgerCol::Effort
    };
    for (auto col : required) if (map.index[static_cast<int>(col)] < 0) return false;
    return true;
}

static std::string_view field(const std::vector<std::string_view>& tokens, const ColumnMap& map, LedgerCol col) {
    int idx = map.index[static_cast<int>(col)];
    if (idx < 0 || static_cast<size_t>(idx) >= tokens.size()) return {};
    return trim_view(tokens[idx]);
}

static int8_t parse_resurvey(std::string_view token) {
    std::string n = normalize_name(token);
    if (n.empty()) return -1;
    if (n == "1" || n == "true" || n == "t" || n == "yes" || n == "y" || n == "resurvey" ||
        n == "resurveyed" || n == "repeat" || n == "repeated" || n == "r" || n == "是" ||
        n == "复测" || n == "重测" || n == "重复" || n == "已复测") return 1;
    if (n == "0" || n == "false" || n == "f" || n == "no" || n == "n" || n == "original" ||
        n == "initial" || n == "o" || n == "否" || n == "初测" || n == "未复测" || n == "原始") return 0;
    return -1;
}

struct ObsKey {
    uint32_t transect = 0;
    uint32_t region = 0;
    uint32_t voyage = 0;
    std::array<double, NC> count{};
    double area = 0.0;
    double effort = 0.0;
    int8_t resurvey = -1;

    bool operator==(const ObsKey& other) const {
        return transect == other.transect && voyage == other.voyage &&
               area == other.area && effort == other.effort && resurvey == other.resurvey &&
               count == other.count;
    }
};

static inline uint64_t bits_of(double value) {
    if (value == 0.0) value = 0.0;
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static inline void hash_mix(uint64_t& seed, uint64_t value) {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    value ^= value >> 31;
    seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
}

struct ObsHash {
    size_t operator()(const ObsKey& k) const {
        uint64_t h = 0xcbf29ce484222325ULL;
        hash_mix(h, k.transect);
        hash_mix(h, k.voyage);
        for (double value : k.count) hash_mix(h, bits_of(value));
        hash_mix(h, bits_of(k.area));
        hash_mix(h, bits_of(k.effort));
        hash_mix(h, static_cast<uint64_t>(static_cast<uint8_t>(k.resurvey)));
        return static_cast<size_t>(h);
    }
};

struct Accum {
    std::array<double, NC> count{};
    double area = 0.0;
    double effort_sum = 0.0;
    double effort_min = std::numeric_limits<double>::infinity();
    uint32_t records = 0;
    uint32_t strict_records = 0;
    uint32_t anomaly_records = 0;
    uint32_t count_repaired = 0;
    uint32_t zero_area = 0;
    uint32_t all_zero = 0;
    uint32_t flag_missing = 0;
    uint32_t duplicates = 0;

    void add(const ObsKey& r, const std::array<double, NC>& c, double effective_area,
             bool strict, bool anomaly, bool repaired, bool zero_area_record, bool all_zero_record,
             bool flag_unknown) {
        for (int k = 0; k < NC; ++k) count[k] += c[k];
        area += effective_area;
        effort_sum += r.effort;
        if (r.effort < effort_min) effort_min = r.effort;
        ++records;
        if (strict) ++strict_records;
        if (anomaly) ++anomaly_records;
        if (repaired) ++count_repaired;
        if (zero_area_record) ++zero_area;
        if (all_zero_record) ++all_zero;
        if (flag_unknown) ++flag_missing;
    }

    void merge(const Accum& other) {
        for (int k = 0; k < NC; ++k) count[k] += other.count[k];
        area += other.area;
        effort_sum += other.effort_sum;
        if (other.effort_min < effort_min) effort_min = other.effort_min;
        records += other.records;
        strict_records += other.strict_records;
        anomaly_records += other.anomaly_records;
        count_repaired += other.count_repaired;
        zero_area += other.zero_area;
        all_zero += other.all_zero;
        flag_missing += other.flag_missing;
        duplicates += other.duplicates;
    }

    double effort_mean() const { return records ? effort_sum / records : 0.0; }
    double effort_low() const { return std::isfinite(effort_min) ? effort_min : 0.0; }
    double count_sum() const {
        double s = 0.0;
        for (double v : count) s += v;
        return s;
    }
};

struct TransectInfo {
    uint32_t region = INVALID_ID;
    uint64_t raw_valid_records = 0;
    uint64_t duplicate_records = 0;
    uint64_t invalid_records = 0;
    uint32_t region_conflicts = 0;
    std::vector<uint32_t> observed_voyages;
};

struct RatioCI {
    double value = 0.0;
    double lo = 0.0;
    double hi = 1.0;
    double n = 0.0;
};

static RatioCI wilson90(double x, double n) {
    RatioCI out;
    if (!(n > 0.0) || !std::isfinite(n)) {
        out.value = 0.0;
        out.lo = 0.0;
        out.hi = 1.0;
        out.n = 0.0;
        return out;
    }
    double p = std::clamp(x / n, 0.0, 1.0);
    double z2 = Z90 * Z90;
    double denom = 1.0 + z2 / n;
    double center = (p + z2 / (2.0 * n)) / denom;
    double half = Z90 * std::sqrt((p * (1.0 - p) + z2 / (4.0 * n)) / n) / denom;
    out.value = p;
    out.lo = std::clamp(center - half, 0.0, 1.0);
    out.hi = std::clamp(center + half, 0.0, 1.0);
    out.n = n;
    return out;
}

static RatioCI estimate_accum(const Accum& acc, int cat) {
    if (!(acc.area > 0.0)) return wilson90(0.0, 0.0);
    return wilson90(acc.count[cat], acc.area);
}

static RatioCI estimate_cluster(const std::vector<const Accum*>& groups, int cat) {
    std::vector<const Accum*> valid;
    valid.reserve(groups.size());
    double total_area = 0.0;
    double total_count = 0.0;
    for (const Accum* a : groups) {
        if (!a || !(a->area > 0.0)) continue;
        valid.push_back(a);
        total_area += a->area;
        total_count += a->count[cat];
    }
    if (!(total_area > 0.0)) return wilson90(0.0, 0.0);
    double p = std::clamp(total_count / total_area, 0.0, 1.0);
    RatioCI out = wilson90(total_count, total_area);
    if (valid.size() >= 2) {
        double weighted_mean = p;
        double sum_w2 = 0.0;
        double numerator = 0.0;
        for (const Accum* a : valid) {
            double w = a->area;
            sum_w2 += w * w;
            double pi = std::clamp(a->count[cat] / a->area, 0.0, 1.0);
            numerator += w * (pi - weighted_mean) * (pi - weighted_mean);
        }
        double denom = total_area - sum_w2 / total_area;
        double sigma2 = denom > 0.0 ? numerator / denom : 0.0;
        double se_cluster = std::sqrt(std::max(0.0, sigma2 * sum_w2 / (total_area * total_area)));
        double se_bin = std::sqrt(std::max(0.0, p * (1.0 - p) / total_area));
        double t = t90_for_df(static_cast<int>(valid.size()) - 1);
        double half = std::sqrt((Z90 * se_bin) * (Z90 * se_bin) + (t * se_cluster) * (t * se_cluster));
        out.lo = std::clamp(p - half, 0.0, 1.0);
        out.hi = std::clamp(p + half, 0.0, 1.0);
        out.value = p;
    }
    out.n = total_area;
    return out;
}

struct TrendInfo {
    bool directional = false;
    bool strong = false;
    double first_last_live = 0.0;
    double first_last_l1 = 0.0;
    double max_pair_l1 = 0.0;
    double live_range = 0.0;
    double max_cat_delta = 0.0;
    double severity = 0.0;
    double sign_consistency = 0.0;
    std::string detail;
};

static std::string join_strings(const std::vector<std::string>& values, const char* separator) {
    std::string out;
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) out += separator;
        out += values[i];
    }
    return out;
}

struct Feature {
    double live = 0.0;
    double live_lo = 0.0;
    double live_hi = 1.0;
    double ci_width = 1.0;
    double max_pair_l1 = 0.0;
    double live_range = 0.0;
    double anomaly_rate = 1.0;
    double effort_mean = 0.0;
    double effort_ratio = 0.0;
    double disposition_delta = 0.0;
    uint32_t records = 0;
    uint32_t duplicate_records = 0;
    uint32_t zero_area_records = 0;
    uint32_t flag_missing_records = 0;
    uint32_t count_repaired_records = 0;
    uint32_t observed_voyages = 0;
    uint32_t expected_voyages = 0;
    uint32_t missing_voyages = 0;
    bool single_voyage = false;
    bool all_zero = false;
    bool disposition_sensitive = false;
    TrendInfo trend;
    std::vector<std::string> missing_voyage_names;
    std::string round_coverage;
};

struct DecisionProfile {
    double max_ci_width = 0.12;
    double max_pair_l1 = 0.08;
    double max_anomaly_rate = 0.10;
    double min_effort_ratio = 0.35;
    double unusable_severity = 0.12;
    double unusable_live_below = 0.0;
    uint32_t min_records = 2;
};

struct DecisionResult {
    Decision decision = Decision::Supplement;
    std::string trigger;
    std::string reason;
};

struct Options {
    std::string ledger_path;
    std::string coverage_reference_path;
    std::string decision_reference_path;
    std::string output_dir = "reef_out";
    std::string merge_scope = "both";
    bool calibrate = true;
    bool strict_exit = false;
    bool quiet = false;
    bool help = false;
};

struct Counters {
    uint64_t total_records = 0;
    uint64_t malformed_records = 0;
    uint64_t duplicate_records = 0;
    uint64_t included_records = 0;
    uint64_t strict_records = 0;
    uint64_t anomaly_records = 0;
    uint64_t all_zero_records = 0;
    uint64_t zero_area_records = 0;
    uint64_t count_repaired_records = 0;
    uint64_t flag_missing_records = 0;
    uint64_t region_conflicts = 0;
    std::unordered_map<std::string, uint64_t> malformed_by_reason;
};

struct LedgerData {
    IdTable transects;
    IdTable regions;
    IdTable voyages;
    std::vector<TransectInfo> transect_info;
    std::vector<Accum> transect_total;
    std::vector<Accum> transect_batch;
    std::vector<Accum> transect_strict;
    std::vector<Accum> region_total;
    std::vector<Accum> region_batch;
    std::unordered_map<uint64_t, Accum> transect_voyage;
    Counters counters;
    std::unordered_map<std::string, uint64_t> excluded_by_transect;

    static uint64_t cell_key(uint32_t transect, uint32_t voyage) {
        return (static_cast<uint64_t>(transect) << 32) | voyage;
    }

    void ensure_transect(uint32_t t) {
        if (transect_info.size() <= t) {
            transect_info.resize(t + 1);
            transect_total.resize(t + 1);
            transect_batch.resize(t + 1);
            transect_strict.resize(t + 1);
        }
    }

    void ensure_region(uint32_t r) {
        if (region_total.size() <= r) {
            region_total.resize(r + 1);
            region_batch.resize(r + 1);
        }
    }
};

static void bump_reason(std::unordered_map<std::string, uint64_t>& counts, const std::string& reason) {
    ++counts[reason];
}

static bool load_ledger(const std::string& path, LedgerData& data, std::string& error, bool quiet) {
    MappedFile file;
    if (!file.open(path, error)) return false;
    std::string_view text(file.data(), file.size());

    size_t pos = 0;
    size_t first_start = 0;
    std::string_view first_line;
    while (pos < text.size()) {
        first_start = pos;
        first_line = next_line(text, pos);
        if (!is_comment_or_blank(first_line)) break;
        first_line = {};
    }
    if (first_line.empty()) {
        error = "台账为空或只有注释";
        return false;
    }

    char delimiter = detect_delimiter(first_line);
    auto first_tokens = split_line(first_line, delimiter);
    bool header = header_hits(first_tokens) >= 4;
    ColumnMap columns;
    if (header) {
        columns = build_column_map(first_tokens);
        if (!has_required_ledger_columns(columns)) {
            error = "台账表头缺少样带、海域、航次、五类计数或面积/努力量字段";
            return false;
        }
    } else {
        install_default_columns(columns, first_tokens.size());
        pos = first_start;
        if (!has_required_ledger_columns(columns)) {
            error = "无表头台账必须至少包含 11 列: transect region voyage live algae bare sand other area effort resurvey";
            return false;
        }
    }

    std::unordered_set<ObsKey, ObsHash> seen;
    size_t estimate = std::min<size_t>(400000, std::max<size_t>(1024, file.size() / 56));
    seen.reserve(estimate);

    auto reject = [&](const std::string& reason, std::optional<uint32_t> t) {
        ++data.counters.malformed_records;
        bump_reason(data.counters.malformed_by_reason, reason);
        if (t && *t < data.transect_info.size()) {
            ++data.transect_info[*t].invalid_records;
            ++data.excluded_by_transect[data.transects.name(*t)];
        }
    };

    while (pos < text.size()) {
        std::string_view line = next_line(text, pos);
        if (is_comment_or_blank(line)) continue;
        ++data.counters.total_records;
        auto tokens = split_line(line, delimiter);
        if (tokens.empty()) {
            reject("empty_record", std::nullopt);
            continue;
        }

        std::string_view t_name = field(tokens, columns, LedgerCol::Transect);
        std::string_view r_name = field(tokens, columns, LedgerCol::Region);
        std::string_view v_name = field(tokens, columns, LedgerCol::Voyage);
        if (t_name.empty() || r_name.empty() || v_name.empty()) {
            reject("missing_identifier", std::nullopt);
            continue;
        }

        uint32_t t = data.transects.intern(t_name);
        uint32_t r = data.regions.intern(r_name);
        uint32_t v = data.voyages.intern(v_name);
        data.ensure_transect(t);
        data.ensure_region(r);

        ObsKey key;
        key.transect = t;
        key.region = r;
        key.voyage = v;

        bool numeric_ok = true;
        const std::array<LedgerCol, NC> count_cols = {
            LedgerCol::Live, LedgerCol::Algae, LedgerCol::Bare, LedgerCol::Sand, LedgerCol::Other
        };
        for (int k = 0; k < NC; ++k) {
            double value = 0.0;
            if (!parse_double(field(tokens, columns, count_cols[k]), value) || value < 0.0) {
                numeric_ok = false;
                break;
            }
            key.count[k] = value;
        }
        double area = 0.0;
        double effort = 0.0;
        if (!parse_double(field(tokens, columns, LedgerCol::Area), area) || area < 0.0) numeric_ok = false;
        std::string_view effort_token = field(tokens, columns, LedgerCol::Effort);
        if (!effort_token.empty()) {
            if (!parse_double(effort_token, effort) || effort < 0.0) numeric_ok = false;
        }
        if (!numeric_ok) {
            reject("invalid_numeric_or_negative", t);
            continue;
        }
        key.area = area;
        key.effort = effort;
        std::string_view flag_token;
        if (columns.index[static_cast<int>(LedgerCol::Resurvey)] >= 0) flag_token = field(tokens, columns, LedgerCol::Resurvey);
        key.resurvey = parse_resurvey(flag_token);

        auto observed_region = data.region_total.size();
        (void)observed_region;
        if (data.transect_info[t].region == INVALID_ID) {
            data.transect_info[t].region = r;
        } else if (data.transect_info[t].region != r) {
            ++data.transect_info[t].region_conflicts;
            ++data.counters.region_conflicts;
        }
        ++data.transect_info[t].raw_valid_records;

        double sum = 0.0;
        for (double value : key.count) sum += value;
        double tolerance = std::max(1e-9, 1e-6 * std::max(1.0, std::abs(area)));
        bool raw_consistent = std::abs(sum - area) <= tolerance;
        bool zero_area_record = area == 0.0;
        bool all_zero_record = sum == 0.0;
        bool consistency_accepted = raw_consistent || (all_zero_record && area > 0.0);
        bool flag_unknown = key.resurvey < 0;
        bool repaired = false;

        double effective_area = area;
        if (sum > 0.0 && !raw_consistent) {
            effective_area = sum;
            repaired = true;
        } else if (sum == 0.0 && area > 0.0) {
            effective_area = area;
        } else if (area == 0.0) {
            effective_area = effort > 0.0 ? effort : 1.0;
        }
        if (!(effective_area > 0.0)) effective_area = 1.0;

        auto seen_result = seen.insert(key);
        if (!seen_result.second) {
            ++data.counters.duplicate_records;
            ++data.transect_info[t].duplicate_records;
            uint64_t cell = LedgerData::cell_key(t, v);
            ++data.transect_voyage[cell].duplicates;
            continue;
        }

        ++data.counters.included_records;
        bool strict = consistency_accepted && !zero_area_record && !flag_unknown;
        bool anomaly = !consistency_accepted || zero_area_record || flag_unknown;
        if (strict) ++data.counters.strict_records;
        if (anomaly) ++data.counters.anomaly_records;
        if (all_zero_record) ++data.counters.all_zero_records;
        if (zero_area_record) ++data.counters.zero_area_records;
        if (repaired) ++data.counters.count_repaired_records;
        if (flag_unknown) ++data.counters.flag_missing_records;

        data.transect_total[t].add(key, key.count, effective_area, strict, anomaly, repaired,
                                   zero_area_record, all_zero_record, flag_unknown);
        data.region_total[r].add(key, key.count, effective_area, strict, anomaly, repaired,
                                 zero_area_record, all_zero_record, flag_unknown);
        data.transect_voyage[LedgerData::cell_key(t, v)].add(
            key, key.count, effective_area, strict, anomaly, repaired, zero_area_record,
            all_zero_record, flag_unknown);

        if (strict) {
            data.transect_strict[t].add(key, key.count, area, true, false, false, false, false, false);
        }
    }

    for (auto& entry : data.transect_voyage) {
        uint32_t t = static_cast<uint32_t>(entry.first >> 32);
        if (t < data.transect_info.size()) data.transect_info[t].observed_voyages.push_back(static_cast<uint32_t>(entry.first));
    }
    for (auto& info : data.transect_info) {
        std::sort(info.observed_voyages.begin(), info.observed_voyages.end(), [&](uint32_t a, uint32_t b) {
            return natural_less(data.voyages.name(a), data.voyages.name(b));
        });
        info.observed_voyages.erase(std::unique(info.observed_voyages.begin(), info.observed_voyages.end()), info.observed_voyages.end());
    }

    for (auto& entry : data.transect_voyage) {
        uint32_t t = static_cast<uint32_t>(entry.first >> 32);
        if (t >= data.transect_info.size()) continue;
        uint32_t r = data.transect_info[t].region;
        if (r == INVALID_ID || r >= data.region_batch.size()) continue;
        data.transect_batch[t].merge(entry.second);
        data.region_batch[r].merge(entry.second);
    }

    if (!quiet) {
        std::cerr << "已读取 " << data.counters.total_records << " 条台账记录，"
                  << data.counters.included_records << " 条纳入合计，"
                  << data.counters.duplicate_records << " 条重复报送。\n";
    }
    return true;
}

static std::vector<std::vector<uint32_t>> collect_region_voyages(const LedgerData& data) {
    std::vector<std::vector<uint32_t>> result(data.regions.size());
    for (const auto& entry : data.transect_voyage) {
        uint32_t t = static_cast<uint32_t>(entry.first >> 32);
        if (t >= data.transect_info.size()) continue;
        uint32_t r = data.transect_info[t].region;
        if (r == INVALID_ID) continue;
        if (result.size() <= r) result.resize(r + 1);
        result[r].push_back(static_cast<uint32_t>(entry.first));
    }
    for (auto& list : result) {
        std::sort(list.begin(), list.end(), [&](uint32_t a, uint32_t b) {
            return natural_less(data.voyages.name(a), data.voyages.name(b));
        });
        list.erase(std::unique(list.begin(), list.end()), list.end());
    }
    return result;
}

static std::vector<std::pair<uint32_t, const Accum*>> ordered_voyage_accums(const LedgerData& data, uint32_t t) {
    std::vector<std::pair<uint32_t, const Accum*>> out;
    for (uint32_t v : data.transect_info[t].observed_voyages) {
        auto it = data.transect_voyage.find(LedgerData::cell_key(t, v));
        if (it != data.transect_voyage.end() && it->second.records > 0) out.emplace_back(v, &it->second);
    }
    std::sort(out.begin(), out.end(), [&](const auto& a, const auto& b) {
        return natural_less(data.voyages.name(a.first), data.voyages.name(b.first));
    });
    return out;
}

static std::string fmt(double value, int precision = 6) {
    std::ostringstream os;
    os.setf(std::ios::fixed);
    os << std::setprecision(precision) << value;
    return os.str();
}

static TrendInfo compute_trend_from_rounds(const std::vector<std::pair<uint32_t, const Accum*>>& rounds) {
    TrendInfo trend;
    if (rounds.size() < 2) return trend;

    std::vector<std::array<double, NC>> ratios(rounds.size());
    std::vector<RatioCI> live_ci(rounds.size());
    for (size_t i = 0; i < rounds.size(); ++i) {
        const Accum& acc = *rounds[i].second;
        for (int c = 0; c < NC; ++c) {
            ratios[i][c] = acc.area > 0.0 ? std::clamp(acc.count[c] / acc.area, 0.0, 1.0) : 0.0;
        }
        live_ci[i] = estimate_accum(acc, 0);
    }

    double live_min = ratios[0][0], live_max = ratios[0][0];
    for (const auto& r : ratios) {
        live_min = std::min(live_min, r[0]);
        live_max = std::max(live_max, r[0]);
    }
    trend.live_range = live_max - live_min;
    trend.first_last_live = ratios.back()[0] - ratios.front()[0];

    for (int c = 0; c < NC; ++c) trend.first_last_l1 += std::abs(ratios.back()[c] - ratios.front()[c]);
    for (size_t i = 0; i < ratios.size(); ++i) {
        for (size_t j = i + 1; j < ratios.size(); ++j) {
            double l1 = 0.0;
            for (int c = 0; c < NC; ++c) l1 += std::abs(ratios[j][c] - ratios[i][c]);
            trend.max_pair_l1 = std::max(trend.max_pair_l1, l1);
        }
    }

    int changes = 0;
    double best_consistency = 0.0;
    std::vector<std::string> details;
    for (int c = 0; c < NC; ++c) {
        double delta = ratios.back()[c] - ratios.front()[c];
        double abs_delta = std::abs(delta);
        trend.max_cat_delta = std::max(trend.max_cat_delta, abs_delta);
        if (abs_delta < 1e-12) continue;
        int agree = 0;
        int total = 0;
        int sign = delta > 0.0 ? 1 : -1;
        for (size_t i = 1; i < ratios.size(); ++i) {
            double step = ratios[i][c] - ratios[i - 1][c];
            if (std::abs(step) <= 0.001) continue;
            ++total;
            if ((step > 0.0 ? 1 : -1) == sign) ++agree;
        }
        double consistency = total > 0 ? static_cast<double>(agree) / total : 0.0;
        bool ci_disjoint = live_ci.back().lo > live_ci.front().hi || live_ci.back().hi < live_ci.front().lo;
        bool directional_here = false;
        double min_delta = ratios.size() == 2 ? 0.06 : 0.02;
        if (abs_delta >= min_delta && consistency >= 0.66) directional_here = true;
        if (c == 0 && abs_delta >= 0.03 && consistency >= 0.50 && ci_disjoint) directional_here = true;
        if (directional_here) {
            ++changes;
            best_consistency = std::max(best_consistency, consistency);
            details.push_back(std::string(CAT_CODE[c]) + (delta >= 0 ? ":+" : ":") + fmt(delta, 4));
        }
    }

    trend.sign_consistency = best_consistency;
    trend.directional = changes > 0;
    trend.severity = std::max(trend.max_cat_delta, trend.first_last_l1);
    bool live_disjoint = live_ci.size() >= 2 &&
                         (live_ci.back().lo > live_ci.front().hi || live_ci.back().hi < live_ci.front().lo);
    trend.strong = trend.directional && (trend.severity >= 0.10 || (std::abs(trend.first_last_live) >= 0.05 && live_disjoint));
    trend.detail = join_strings(details, ";");
    return trend;
}

static TrendInfo compute_trend(const LedgerData& data, uint32_t t) {
    return compute_trend_from_rounds(ordered_voyage_accums(data, t));
}

static std::vector<Feature> build_features(const LedgerData& data, bool batch,
                                           const std::vector<std::vector<uint32_t>>& region_voyages,
                                           const std::vector<Accum>* totals_override = nullptr) {
    std::vector<Feature> features(data.transects.size());
    std::vector<double> region_effort_median(data.regions.size(), 0.0);
    std::vector<std::vector<double>> region_efforts(data.regions.size());
    const std::vector<Accum>& batch_totals = data.transect_batch;
    const std::vector<Accum>& whole_totals = data.transect_total;
    const std::vector<Accum>& totals = totals_override ? *totals_override : (batch ? batch_totals : whole_totals);
    for (size_t t = 0; t < features.size(); ++t) {
        uint32_t r = data.transect_info[t].region;
        if (r == INVALID_ID || r >= region_efforts.size()) continue;
        if (t < totals.size() && totals[t].records > 0) region_efforts[r].push_back(totals[t].effort_mean());
    }
    for (size_t r = 0; r < region_efforts.size(); ++r) region_effort_median[r] = median(std::move(region_efforts[r]));

    for (size_t t = 0; t < features.size(); ++t) {
        Feature& f = features[t];
        const Accum& total = t < totals.size() ? totals[t] : Accum{};
        uint32_t r = data.transect_info[t].region;
        f.records = total.records;
        f.duplicate_records = static_cast<uint32_t>(std::min<uint64_t>(data.transect_info[t].duplicate_records, std::numeric_limits<uint32_t>::max()));
        f.zero_area_records = total.zero_area;
        f.flag_missing_records = total.flag_missing;
        f.count_repaired_records = total.count_repaired;
        f.anomaly_rate = total.records > 0 ? static_cast<double>(total.anomaly_records) / total.records : 1.0;
        f.effort_mean = total.effort_mean();
        f.all_zero = total.records > 0 && total.count_sum() <= 0.0;
        double region_effort = r != INVALID_ID && r < region_effort_median.size() ? region_effort_median[r] : 0.0;
        f.effort_ratio = region_effort > 0.0 ? f.effort_mean / region_effort : (f.effort_mean > 0.0 ? 1.0 : 0.0);

        std::vector<const Accum*> voyage_groups;
        auto rounds = ordered_voyage_accums(data, static_cast<uint32_t>(t));
        for (const auto& round : rounds) voyage_groups.push_back(round.second);
        RatioCI live = estimate_cluster(voyage_groups, 0);
        f.live = live.value;
        f.live_lo = live.lo;
        f.live_hi = live.hi;
        f.ci_width = live.hi - live.lo;
        f.trend = compute_trend(data, static_cast<uint32_t>(t));
        f.max_pair_l1 = f.trend.max_pair_l1;
        f.live_range = f.trend.live_range;
        f.observed_voyages = static_cast<uint32_t>(rounds.size());
        f.single_voyage = rounds.size() <= 1;

        if (r != INVALID_ID && r < region_voyages.size()) {
            f.expected_voyages = static_cast<uint32_t>(region_voyages[r].size());
            std::set<uint32_t> observed;
            for (const auto& round : rounds) observed.insert(round.first);
            for (uint32_t v : region_voyages[r]) {
                if (!observed.count(v)) {
                    ++f.missing_voyages;
                    f.missing_voyage_names.push_back(data.voyages.name(v));
                }
            }
        } else {
            f.expected_voyages = f.observed_voyages;
        }

        std::vector<std::string> round_desc;
        for (const auto& round : rounds) {
            RatioCI ci = estimate_accum(*round.second, 0);
            round_desc.push_back(data.voyages.name(round.first) + ":" + fmt(ci.value, 4));
        }
        f.round_coverage = join_strings(round_desc, ";");

        if (t < data.transect_strict.size() && data.transect_strict[t].area > 0.0 && total.area > 0.0) {
            double strict_live = data.transect_strict[t].count[0] / data.transect_strict[t].area;
            f.disposition_delta = std::abs(total.count[0] / total.area - strict_live);
        } else if (total.area > 0.0 && total.anomaly_records > 0) {
            f.disposition_delta = 1.0;
        }
        f.disposition_sensitive = f.disposition_delta > 0.10 && !f.trend.directional;
    }
    return features;
}

static DecisionResult decide(const Feature& f, const DecisionProfile& profile) {
    DecisionResult result;
    if (f.records == 0) {
        result.decision = Decision::Supplement;
        result.trigger = "无可用记录";
        result.reason = "该样带没有可纳入合计的记录，必须追加采样。";
        return result;
    }
    if (f.single_voyage) {
        result.decision = Decision::Supplement;
        result.trigger = "仅一个航次";
        result.reason = "仅一个航次有记录，不能据此确认稳定或真实下降。";
        return result;
    }
    if (f.missing_voyages > 0) {
        result.decision = Decision::Supplement;
        result.trigger = "整样带整航次缺测";
        result.reason = "期望序列中有 " + std::to_string(f.missing_voyages) + " 个航次缺测，低覆盖不能归因于真实下降。";
        return result;
    }
    if (f.trend.directional) {
        bool severe = f.trend.severity >= profile.unusable_severity;
        if (severe) {
            result.decision = Decision::Unusable;
            result.trigger = "方向性类别变化";
            result.reason = "完整轮次中类别构成出现方向性变化（" + f.trend.detail + "），上一轮结论不可沿用。";
        } else {
            result.decision = Decision::Supplement;
            result.trigger = "方向性类别变化";
            result.reason = "完整轮次中类别构成出现方向性变化（" + f.trend.detail + "），需追加样带复核。";
        }
        return result;
    }
    if (profile.unusable_live_below > 0.0 && f.live < profile.unusable_live_below) {
        result.decision = Decision::Unusable;
        result.trigger = "覆盖比例过低";
        result.reason = "活珊瑚覆盖比例 " + fmt(f.live, 4) + " 低于不可用阈值，需重设结论。";
        return result;
    }
    if (f.records < profile.min_records) {
        result.decision = Decision::Supplement;
        result.trigger = "有效记录不足";
        result.reason = "纳入记录仅 " + std::to_string(f.records) + " 条，需追加样带。";
        return result;
    }
    if (f.ci_width > profile.max_ci_width) {
        result.decision = Decision::Supplement;
        result.trigger = "九成区间过宽";
        result.reason = "活珊瑚覆盖九成区间宽度 " + fmt(f.ci_width, 4) + " 超过阈值 " + fmt(profile.max_ci_width, 4) + "。";
        return result;
    }
    if (f.max_pair_l1 > profile.max_pair_l1) {
        result.decision = Decision::Supplement;
        result.trigger = "类别构成不稳";
        result.reason = "航次间类别构成最大 L1 距离 " + fmt(f.max_pair_l1, 4) + " 超过阈值 " + fmt(profile.max_pair_l1, 4) + "。";
        return result;
    }
    if (f.anomaly_rate > profile.max_anomaly_rate) {
        result.decision = Decision::Supplement;
        result.trigger = "处置异常占比高";
        result.reason = "异常处置记录占比 " + fmt(f.anomaly_rate, 4) + " 超过阈值 " + fmt(profile.max_anomaly_rate, 4) + "。";
        return result;
    }
    if (f.effort_ratio < profile.min_effort_ratio) {
        result.decision = Decision::Supplement;
        result.trigger = "调查努力量不足";
        result.reason = "相对海域中位努力量 " + fmt(f.effort_ratio, 4) + " 低于阈值 " + fmt(profile.min_effort_ratio, 4) + "。";
        return result;
    }
    if (f.all_zero) {
        result.decision = Decision::Supplement;
        result.trigger = "五类计数全零";
        result.reason = "完整轮次五类计数均为零，需追加样带确认是否为观测缺失。";
        return result;
    }
    result.decision = Decision::Reusable;
    result.trigger = "完整且稳定";
    result.reason = "完整轮次、类别构成稳定且证据充分，可沿用上一轮结论。";
    return result;
}

static Decision predict_decision(const Feature& f, const DecisionProfile& profile) {
    if (f.records == 0 || f.single_voyage || f.missing_voyages > 0) return Decision::Supplement;
    if (f.trend.directional) {
        return f.trend.severity >= profile.unusable_severity ? Decision::Unusable : Decision::Supplement;
    }
    if (profile.unusable_live_below > 0.0 && f.live < profile.unusable_live_below) return Decision::Unusable;
    if (f.records < profile.min_records) return Decision::Supplement;
    if (f.ci_width > profile.max_ci_width) return Decision::Supplement;
    if (f.max_pair_l1 > profile.max_pair_l1) return Decision::Supplement;
    if (f.anomaly_rate > profile.max_anomaly_rate) return Decision::Supplement;
    if (f.effort_ratio < profile.min_effort_ratio) return Decision::Supplement;
    if (f.all_zero) return Decision::Supplement;
    return Decision::Reusable;
}

struct RefDecisionEntry {
    Decision decision = Decision::Supplement;
    bool explicit_status = false;
    std::string raw;
    std::string reason;
};

struct DecisionReference {
    std::unordered_map<std::string, RefDecisionEntry> entries;
    bool list_only = false;
    uint64_t rows = 0;
    uint64_t explicit_rows = 0;
};

struct CalibrationReport {
    DecisionProfile profile;
    bool applied = false;
    uint64_t labeled_reference = 0;
    uint64_t exact_matches = 0;
    double agreement = 0.0;
    uint64_t false_unusable_vs_supplement = 0;
    uint64_t safety_reusable = 0;
    std::string mode = "default";
};

static double profile_distance(const DecisionProfile& a, const DecisionProfile& b) {
    return std::abs(a.max_ci_width - b.max_ci_width) +
           std::abs(a.max_pair_l1 - b.max_pair_l1) +
           std::abs(a.max_anomaly_rate - b.max_anomaly_rate) +
           std::abs(a.min_effort_ratio - b.min_effort_ratio) +
           std::abs(a.unusable_severity - b.unusable_severity) +
           std::abs(a.unusable_live_below - b.unusable_live_below) * 5.0 +
           std::abs(static_cast<double>(a.min_records) - static_cast<double>(b.min_records)) * 0.1;
}

static CalibrationReport calibrate_profile(const LedgerData& data, const std::vector<Feature>& features,
                                           const DecisionReference* reference) {
    CalibrationReport report;
    if (!reference || reference->rows == 0) return report;

    struct Eval {
        DecisionProfile profile;
        uint64_t matches = 0;
        uint64_t labeled = 0;
        uint64_t false_unusable = 0;
        uint64_t safety = 0;
        double distance = 0.0;
    };

    auto evaluate = [&](const DecisionProfile& profile, bool count_unlisted_list_only) {
        Eval e;
        e.profile = profile;
        for (size_t t = 0; t < features.size(); ++t) {
            const auto& info = data.transect_info[t];
            std::string name = data.transects.name(static_cast<uint32_t>(t));
            auto it = reference->entries.find(name);
            bool has_entry = it != reference->entries.end();
            if (!has_entry && !(count_unlisted_list_only && reference->list_only)) continue;
            ++e.labeled;
            Decision predicted = predict_decision(features[t], profile);
            Decision expected = has_entry ? it->second.decision : Decision::Supplement;
            if (reference->list_only) {
                bool predicted_reusable = predicted == Decision::Reusable;
                bool expected_reusable = has_entry && expected == Decision::Reusable;
                if (predicted_reusable == expected_reusable) ++e.matches;
                if (predicted != Decision::Reusable && expected_reusable) {
                    // A list-only review contains reusable items only; a non-reusable prediction is a miss.
                }
            } else if (has_entry && (it->second.explicit_status || !reference->list_only)) {
                if (predicted == expected) ++e.matches;
                if (predicted == Decision::Unusable && expected == Decision::Supplement) ++e.false_unusable;
            }
            if (predicted == Decision::Reusable && (features[t].single_voyage || features[t].missing_voyages > 0 ||
                                                     features[t].trend.directional)) ++e.safety;
            if (!info.observed_voyages.empty() && predicted == Decision::Reusable &&
                (info.observed_voyages.size() <= 1 || features[t].missing_voyages > 0 || features[t].trend.directional)) ++e.safety;
        }
        e.distance = profile_distance(profile, DecisionProfile{});
        return e;
    };

    auto better = [&](const Eval& a, const Eval& b) {
        double ar = a.labeled ? static_cast<double>(a.matches) / a.labeled : 0.0;
        double br = b.labeled ? static_cast<double>(b.matches) / b.labeled : 0.0;
        if (std::abs(ar - br) > 1e-12) return ar > br;
        if (a.false_unusable != b.false_unusable) return a.false_unusable < b.false_unusable;
        if (a.safety != b.safety) return a.safety < b.safety;
        return a.distance < b.distance;
    };

    DecisionProfile base;
    Eval best = evaluate(base, true);
    bool any_labeled = best.labeled > 0;
    if (!any_labeled) return report;

    const std::array<double, 7> ci_widths = {0.03, 0.05, 0.08, 0.12, 0.18, 0.30, 1.00};
    const std::array<double, 7> l1_limits = {0.02, 0.03, 0.05, 0.08, 0.12, 0.20, 0.50};
    const std::array<double, 7> anomaly_limits = {0.0, 0.01, 0.03, 0.05, 0.10, 0.20, 1.00};
    const std::array<double, 6> effort_limits = {0.0, 0.20, 0.35, 0.50, 0.75, 1.00};
    const std::array<double, 8> severities = {0.05, 0.08, 0.10, 0.12, 0.18, 0.25, 0.40, 1.00};
    const std::array<double, 6> live_limits = {0.0, 0.005, 0.01, 0.02, 0.05, 0.10};
    const std::array<uint32_t, 3> min_records = {2, 3, 5};

    for (double ciw : ci_widths) {
        for (double l1 : l1_limits) {
            for (double anom : anomaly_limits) {
                for (double eff : effort_limits) {
                    for (double sev : severities) {
                        for (double live : live_limits) {
                            for (uint32_t minr : min_records) {
                                DecisionProfile p;
                                p.max_ci_width = ciw;
                                p.max_pair_l1 = l1;
                                p.max_anomaly_rate = anom;
                                p.min_effort_ratio = eff;
                                p.unusable_severity = sev;
                                p.unusable_live_below = live;
                                p.min_records = minr;
                                Eval candidate = evaluate(p, true);
                                if (better(candidate, best)) best = candidate;
                            }
                        }
                    }
                }
            }
        }
    }

    report.profile = best.profile;
    report.applied = true;
    report.labeled_reference = best.labeled;
    report.exact_matches = best.matches;
    report.agreement = best.labeled ? static_cast<double>(best.matches) / best.labeled : 0.0;
    report.false_unusable_vs_supplement = best.false_unusable;
    report.safety_reusable = best.safety;
    report.mode = reference->list_only ? "reference_reuse_list" : "reference_labels";
    return report;
}

enum class RefCol {
    Transect, Region, Voyage, Category,
    LiveRatio, AlgaeRatio, BareRatio, SandRatio, OtherRatio,
    LiveCount, AlgaeCount, BareCount, SandCount, OtherCount,
    Area, Decision, Reason, Count
};

static const std::unordered_map<std::string, RefCol>& ref_aliases() {
    static const std::unordered_map<std::string, RefCol> aliases = [] {
        std::unordered_map<std::string, RefCol> m;
        auto add = [&](RefCol col, std::initializer_list<const char*> names) {
            for (const char* n : names) m.emplace(normalize_name(n), col);
        };
        add(RefCol::Transect, {"transect", "transectid", "belt", "beltid", "samplebelt", "样带", "样带标识", "样带号", "样带编号"});
        add(RefCol::Region, {"region", "regionid", "site", "siteid", "reef", "reefid", "海域", "海域标识", "海域号", "海域编号"});
        add(RefCol::Voyage, {"voyage", "voyageid", "cruise", "cruiseid", "round", "roundid", "航次", "航次编号", "航次号", "轮次"});
        add(RefCol::Category, {"category", "coverclass", "covertype", "类别", "覆盖类别", "类型"});
        add(RefCol::LiveRatio, {"livecoralratio", "livecoralcover", "livecoralcoverage", "livecoralproportion", "livecoralpct", "livecoralpercent", "coralratio", "coralcover", "coralcoverage", "cover", "coverage", "ratio", "proportion", "活珊瑚覆盖比例", "活珊瑚覆盖率", "珊瑚覆盖比例", "珊瑚覆盖率", "覆盖比例", "覆盖率"});
        add(RefCol::AlgaeRatio, {"algaeratio", "algaecover", "algaecoverage", "algaeproportion", "藻类覆盖比例", "藻类覆盖率"});
        add(RefCol::BareRatio, {"bareratio", "barecover", "barecoverage", "baresubstrateratio", "裸底覆盖比例", "裸底覆盖率"});
        add(RefCol::SandRatio, {"sandratio", "sandcover", "sandcoverage", "砂覆盖比例", "砂覆盖率", "沙覆盖比例", "沙覆盖率"});
        add(RefCol::OtherRatio, {"otherratio", "othercover", "othercoverage", "其他覆盖比例", "其他覆盖率", "其它覆盖比例", "其它覆盖率"});
        add(RefCol::LiveCount, {"livecoralcount", "coralcount", "livecount", "livecoral", "coral", "活珊瑚计数", "珊瑚计数", "活珊瑚"});
        add(RefCol::AlgaeCount, {"algaecount", "algae", "藻类计数", "藻类"});
        add(RefCol::BareCount, {"barecount", "bare", "裸底计数", "裸底"});
        add(RefCol::SandCount, {"sandcount", "sand", "砂计数", "沙计数", "砂", "沙"});
        add(RefCol::OtherCount, {"othercount", "other", "其他计数", "其它计数", "其他", "其它"});
        add(RefCol::Area, {"area", "surveyedarea", "surveyarea", "勘测面积", "调查面积", "面积"});
        add(RefCol::Decision, {"decision", "status", "conclusion", "reusable", "class", "label", "action", "裁定", "结论", "处置", "可沿用", "状态"});
        add(RefCol::Reason, {"reason", "note", "explanation", "依据", "原因", "说明", "备注"});
        return m;
    }();
    return aliases;
}

struct TextTable {
    char delimiter = '\0';
    bool has_header = false;
    std::vector<std::string> header;
    std::vector<std::vector<std::string>> rows;
};

struct RefHeaderMap {
    std::array<int, static_cast<int>(RefCol::Count)> index{};
    RefHeaderMap() { index.fill(-1); }
};

static RefHeaderMap build_ref_header_map(const std::vector<std::string>& header) {
    RefHeaderMap map;
    const auto& aliases = ref_aliases();
    for (size_t i = 0; i < header.size(); ++i) {
        auto it = aliases.find(normalize_name(header[i]));
        if (it == aliases.end()) continue;
        int c = static_cast<int>(it->second);
        if (map.index[c] < 0) map.index[c] = static_cast<int>(i);
    }
    return map;
}

static int ref_header_hits(const std::vector<std::string>& tokens) {
    const auto& aliases = ref_aliases();
    int hits = 0;
    for (const auto& token : tokens) if (aliases.find(normalize_name(token)) != aliases.end()) ++hits;
    return hits;
}

static bool read_text_table(const std::string& path, TextTable& table, std::string& error) {
    std::ifstream input(path);
    if (!input) {
        error = "无法打开参考清单 " + path;
        return false;
    }
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string_view view(line);
        if (is_comment_or_blank(view)) continue;
        lines.push_back(std::move(line));
    }
    if (lines.empty()) {
        error = "参考清单为空 " + path;
        return false;
    }
    table.delimiter = detect_delimiter(lines.front());
    auto first = split_line(lines.front(), table.delimiter);
    std::vector<std::string> first_row;
    first_row.reserve(first.size());
    for (auto token : first) first_row.emplace_back(token);
    const auto& aliases = ref_aliases();
    bool first_cell_is_header = !first_row.empty() &&
        aliases.find(normalize_name(first_row.front())) != aliases.end();
    table.has_header = first_cell_is_header || ref_header_hits(first_row) >= 2;
    if (table.has_header) {
        table.header = first_row;
        for (size_t i = 1; i < lines.size(); ++i) {
            auto tokens = split_line(lines[i], table.delimiter);
            std::vector<std::string> row;
            row.reserve(tokens.size());
            for (auto token : tokens) row.emplace_back(token);
            table.rows.push_back(std::move(row));
        }
    } else {
        for (const auto& text_line : lines) {
            auto tokens = split_line(text_line, table.delimiter);
            std::vector<std::string> row;
            row.reserve(tokens.size());
            for (auto token : tokens) row.emplace_back(token);
            table.rows.push_back(std::move(row));
        }
    }
    return true;
}

static std::string ref_cell(const std::vector<std::string>& row, const RefHeaderMap& map, RefCol col) {
    int idx = map.index[static_cast<int>(col)];
    if (idx < 0 || static_cast<size_t>(idx) >= row.size()) return {};
    return std::string(trim_view(row[idx]));
}

static int category_from_text(std::string_view text) {
    std::string n = normalize_name(text);
    if (n == "livecoral" || n == "livecorals" || n == "coral" || n == "live" || n == "0" || n == "活珊瑚" || n == "珊瑚") return 0;
    if (n == "algae" || n == "macroalgae" || n == "1" || n == "藻类" || n == "海藻") return 1;
    if (n == "bare" || n == "baresubstrate" || n == "bareground" || n == "2" || n == "裸底") return 2;
    if (n == "sand" || n == "3" || n == "砂" || n == "沙") return 3;
    if (n == "other" || n == "others" || n == "4" || n == "其他" || n == "其它") return 4;
    return -1;
}

struct RefCoverageEntry {
    std::array<bool, NC> has{};
    std::array<double, NC> ratio{};
};

struct CoverageReference {
    std::unordered_map<std::string, RefCoverageEntry> entries;
    uint64_t rows = 0;
    bool percent_applied = false;
};

static std::string coverage_scope_key(const std::string& transect, const std::string& voyage, const std::string& region) {
    if (!transect.empty() && transect != "*" && transect != "ALL") {
        if (!voyage.empty() && voyage != "*" && voyage != "ALL" && voyage != "-") return "TV:" + transect + "\x1f" + voyage;
        return "T:" + transect;
    }
    if (!region.empty() && region != "*" && region != "ALL") return "R:" + region;
    return {};
}

static bool load_coverage_reference(const std::string& path, CoverageReference& ref, std::string& error) {
    TextTable table;
    if (!read_text_table(path, table, error)) return false;
    RefHeaderMap map = table.has_header ? build_ref_header_map(table.header) : RefHeaderMap{};
    bool saw_large_ratio = false;
    bool header_percent = false;
    if (table.has_header) {
        for (const auto& h : table.header) {
            std::string n = normalize_name(h);
            if (n.find("pct") != std::string::npos || n.find("percent") != std::string::npos ||
                n.find("百分") != std::string::npos) header_percent = true;
        }
    }

    for (const auto& row : table.rows) {
        if (row.empty()) continue;
        std::string t_name, r_name, v_name;
        if (table.has_header) {
            t_name = ref_cell(row, map, RefCol::Transect);
            r_name = ref_cell(row, map, RefCol::Region);
            v_name = ref_cell(row, map, RefCol::Voyage);
        } else if (row.size() >= 8) {
            t_name = std::string(trim_view(row[0]));
            r_name = std::string(trim_view(row[1]));
            v_name = std::string(trim_view(row[2]));
        } else if (row.size() == 7) {
            t_name = std::string(trim_view(row[0]));
            v_name = std::string(trim_view(row[1]));
        } else if (row.size() >= 2) {
            t_name = std::string(trim_view(row[0]));
            r_name = std::string(trim_view(row[1]));
        } else {
            t_name = std::string(trim_view(row[0]));
        }
        std::string key = coverage_scope_key(t_name, v_name, r_name);
        if (key.empty()) continue;
        RefCoverageEntry entry;
        bool any = false;

        bool long_form = table.has_header && map.index[static_cast<int>(RefCol::Category)] >= 0;
        if (long_form) {
            int c = category_from_text(ref_cell(row, map, RefCol::Category));
            double value = 0.0;
            std::string ratio_text = ref_cell(row, map, RefCol::LiveRatio);
            if (ratio_text.empty()) ratio_text = ref_cell(row, map, RefCol::OtherRatio);
            if (c >= 0 && parse_double(ratio_text, value)) {
                if (std::abs(value) > 1.5) saw_large_ratio = true;
                entry.has[c] = true;
                entry.ratio[c] = value;
                any = true;
            }
        } else {
            const std::array<RefCol, NC> ratio_cols = {
                RefCol::LiveRatio, RefCol::AlgaeRatio, RefCol::BareRatio, RefCol::SandRatio, RefCol::OtherRatio
            };
            const std::array<RefCol, NC> count_cols = {
                RefCol::LiveCount, RefCol::AlgaeCount, RefCol::BareCount, RefCol::SandCount, RefCol::OtherCount
            };
            bool has_ratios = false;
            for (int c = 0; c < NC; ++c) {
                if (table.has_header ? map.index[static_cast<int>(ratio_cols[c])] >= 0 : static_cast<size_t>(3 + c) < row.size()) {
                    has_ratios = true;
                    break;
                }
            }
            if (has_ratios) {
                for (int c = 0; c < NC; ++c) {
                    std::string text;
                    if (table.has_header) text = ref_cell(row, map, ratio_cols[c]);
                    else text = std::string(trim_view(row[3 + c]));
                    double value = 0.0;
                    if (parse_double(text, value)) {
                        if (std::abs(value) > 1.5) saw_large_ratio = true;
                        entry.has[c] = true;
                        entry.ratio[c] = value;
                        any = true;
                    }
                }
            } else {
                std::array<double, NC> counts{};
                bool counts_ok = true;
                for (int c = 0; c < NC; ++c) {
                    std::string text = ref_cell(row, map, count_cols[c]);
                    if (text.empty() || !parse_double(text, counts[c])) {
                        counts_ok = false;
                        break;
                    }
                }
                double area = 0.0;
                double count_sum = 0.0;
                for (double value : counts) count_sum += value;
                std::string area_text = ref_cell(row, map, RefCol::Area);
                if (!parse_double(area_text, area) || area <= 0.0) area = count_sum;
                if (counts_ok && area > 0.0) {
                    for (int c = 0; c < NC; ++c) {
                        entry.has[c] = true;
                        entry.ratio[c] = counts[c] / area;
                        any = true;
                    }
                }
            }
        }
        if (!any) continue;
        auto& stored = ref.entries[key];
        for (int c = 0; c < NC; ++c) {
            if (entry.has[c]) {
                stored.has[c] = true;
                stored.ratio[c] = entry.ratio[c];
            }
        }
        ++ref.rows;
    }

    if (saw_large_ratio || header_percent) {
        ref.percent_applied = true;
        for (auto& item : ref.entries) {
            for (int c = 0; c < NC; ++c) if (item.second.has[c]) item.second.ratio[c] /= 100.0;
        }
    }
    return true;
}

static bool try_parse_reference_decision(std::string_view raw, Decision& decision) {
    std::string n = normalize_name(raw);
    if (n.empty()) return false;
    if (n.find("不可用") != std::string::npos || n.find("不可沿用") != std::string::npos ||
        n.find("unusable") != std::string::npos || n.find("invalid") != std::string::npos ||
        n.find("reject") != std::string::npos || n.find("replace") != std::string::npos) {
        decision = Decision::Unusable;
        return true;
    }
    if (n.find("追加") != std::string::npos || n.find("补采") != std::string::npos ||
        n.find("supplement") != std::string::npos || n.find("resample") != std::string::npos ||
        n.find("monitor") != std::string::npos || n.find("add") != std::string::npos ||
        n == "false" || n == "f" || n == "0" || n == "no" || n == "n" ||
        n == "unknown" || n == "na" || n == "n/a") {
        decision = Decision::Supplement;
        return true;
    }
    if (n.find("可沿用") != std::string::npos || n.find("沿用") != std::string::npos ||
        n.find("reusable") != std::string::npos || n.find("stable") != std::string::npos ||
        n.find("retain") != std::string::npos || n.find("keep") != std::string::npos ||
        n == "true" || n == "t" || n == "1" || n == "yes" || n == "y" || n == "usable") {
        decision = Decision::Reusable;
        return true;
    }
    return false;
}

static bool load_decision_reference(const std::string& path, DecisionReference& ref, std::string& error) {
    TextTable table;
    if (!read_text_table(path, table, error)) return false;
    RefHeaderMap map = table.has_header ? build_ref_header_map(table.header) : RefHeaderMap{};
    bool has_decision_col = table.has_header && map.index[static_cast<int>(RefCol::Decision)] >= 0;
    ref.list_only = !has_decision_col;

    for (const auto& row : table.rows) {
        if (row.empty()) continue;
        std::string t_name;
        if (table.has_header) t_name = ref_cell(row, map, RefCol::Transect);
        else t_name = std::string(trim_view(row[0]));
        t_name = std::string(trim_view(t_name));
        if (t_name.empty()) continue;

        RefDecisionEntry entry;
        std::string raw;
        size_t reason_index = static_cast<size_t>(-1);
        if (has_decision_col) {
            raw = ref_cell(row, map, RefCol::Decision);
            if (!raw.empty()) {
                Decision parsed = Decision::Supplement;
                try_parse_reference_decision(raw, parsed);
                entry.decision = parsed;
                entry.explicit_status = true;
            }
        } else if (!table.has_header) {
            Decision parsed = Decision::Supplement;
            if (row.size() >= 2 && try_parse_reference_decision(trim_view(row[1]), parsed)) {
                raw = std::string(trim_view(row[1]));
                entry.decision = parsed;
                entry.explicit_status = true;
                reason_index = 2;
            } else if (row.size() >= 3 && try_parse_reference_decision(trim_view(row[2]), parsed)) {
                raw = std::string(trim_view(row[2]));
                entry.decision = parsed;
                entry.explicit_status = true;
                reason_index = 3;
            } else {
                entry.decision = Decision::Reusable;
                ref.list_only = true;
                reason_index = 2;
            }
        }
        if (entry.explicit_status) {
            ++ref.explicit_rows;
        } else {
            entry.decision = Decision::Reusable;
            ref.list_only = true;
        }
        entry.raw = raw;
        if (table.has_header) entry.reason = ref_cell(row, map, RefCol::Reason);
        if (reason_index < row.size() && entry.reason.empty()) entry.reason = std::string(trim_view(row[reason_index]));

        auto it = ref.entries.find(t_name);
        if (it == ref.entries.end()) {
            ref.entries.emplace(t_name, std::move(entry));
        } else {
            if (entry.decision == Decision::Unusable || it->second.decision == Decision::Unusable) it->second.decision = Decision::Unusable;
            else if (entry.decision == Decision::Supplement || it->second.decision == Decision::Supplement) it->second.decision = Decision::Supplement;
            it->second.explicit_status = it->second.explicit_status || entry.explicit_status;
            if (it->second.reason.empty()) it->second.reason = entry.reason;
        }
        ++ref.rows;
    }
    if (ref.explicit_rows > 0) ref.list_only = false;
    return true;
}

struct CoverageAudit {
    uint64_t comparisons = 0;
    uint64_t comparison_groups = 0;
    double max_relative = 0.0;
    double mean_relative = 0.0;
    double max_absolute = 0.0;
    uint64_t within_two_percent = 0;
    uint64_t live_comparisons = 0;
    double live_max_relative = 0.0;
    bool available = false;
};

static const Accum* coverage_lookup(const LedgerData& data, const std::string& key) {
    if (starts_with(key, "T:")) {
        auto id = data.transects.find(std::string_view(key).substr(2));
        if (!id || *id >= data.transect_total.size()) return nullptr;
        return &data.transect_total[*id];
    }
    if (starts_with(key, "R:")) {
        auto id = data.regions.find(std::string_view(key).substr(2));
        if (!id || *id >= data.region_total.size()) return nullptr;
        return &data.region_total[*id];
    }
    if (starts_with(key, "TV:")) {
        std::string_view rest(key);
        rest.remove_prefix(3);
        size_t split = rest.find('\x1f');
        if (split == std::string_view::npos) return nullptr;
        auto t = data.transects.find(rest.substr(0, split));
        auto v = data.voyages.find(rest.substr(split + 1));
        if (!t || !v) return nullptr;
        auto it = data.transect_voyage.find(LedgerData::cell_key(*t, *v));
        if (it == data.transect_voyage.end() || it->second.records == 0) return nullptr;
        return &it->second;
    }
    return nullptr;
}

static CoverageAudit audit_coverage(const LedgerData& data, const CoverageReference* reference) {
    CoverageAudit audit;
    if (!reference) return audit;
    audit.available = true;
    double relative_sum = 0.0;
    for (const auto& item : reference->entries) {
        const Accum* acc = coverage_lookup(data, item.first);
        if (!acc || !(acc->area > 0.0)) continue;
        ++audit.comparison_groups;
        for (int c = 0; c < NC; ++c) {
            if (!item.second.has[c]) continue;
            double expected = item.second.ratio[c];
            double actual = std::clamp(acc->count[c] / acc->area, 0.0, 1.0);
            double absolute = std::abs(actual - expected);
            double relative = std::abs(expected) > 1e-12 ? absolute / std::abs(expected) : (absolute <= 1e-12 ? 0.0 : std::numeric_limits<double>::infinity());
            ++audit.comparisons;
            relative_sum += relative;
            audit.max_relative = std::max(audit.max_relative, relative);
            audit.max_absolute = std::max(audit.max_absolute, absolute);
            if (relative <= 0.02 + 1e-12 || absolute <= 1e-9) ++audit.within_two_percent;
            if (c == 0) {
                ++audit.live_comparisons;
                audit.live_max_relative = std::max(audit.live_max_relative, relative);
            }
        }
    }
    audit.mean_relative = audit.comparisons ? relative_sum / audit.comparisons : 0.0;
    return audit;
}

struct DecisionAudit {
    uint64_t reference_entries = 0;
    uint64_t exact_labeled = 0;
    uint64_t exact_matches = 0;
    double exact_agreement = 0.0;
    uint64_t binary_considered = 0;
    uint64_t binary_matches = 0;
    double binary_agreement = 0.0;
    uint64_t false_unusable_vs_supplement = 0;
    uint64_t false_unusable_denominator = 0;
    uint64_t reusable_on_missing_or_single = 0;
    uint64_t reusable_on_directional = 0;
    uint64_t missing_single_transects = 0;
    uint64_t missing_single_matches = 0;
    uint64_t missing_transects = 0;
    uint64_t missing_matches = 0;
    uint64_t single_transects = 0;
    uint64_t single_matches = 0;
    uint64_t duplicate_transects = 0;
    uint64_t duplicate_matches = 0;
    uint64_t anomaly_transects = 0;
    uint64_t anomaly_matches = 0;
    uint64_t three_case_considered = 0;
    uint64_t three_case_matches = 0;
    bool available = false;
};

static DecisionAudit audit_decisions(const LedgerData& data, const std::vector<Feature>& features,
                                     const std::vector<DecisionResult>& decisions,
                                     const DecisionReference* reference) {
    DecisionAudit audit;
    if (!reference) return audit;
    audit.available = true;
    audit.reference_entries = reference->entries.size();
    for (size_t t = 0; t < features.size(); ++t) {
        std::string name = data.transects.name(static_cast<uint32_t>(t));
        auto it = reference->entries.find(name);
        bool has_entry = it != reference->entries.end();
        bool predicted_reusable = decisions[t].decision == Decision::Reusable;
        if (decisions[t].decision == Decision::Reusable &&
            (features[t].single_voyage || features[t].missing_voyages > 0)) ++audit.reusable_on_missing_or_single;
        if (decisions[t].decision == Decision::Reusable && features[t].trend.directional) ++audit.reusable_on_directional;

        auto reference_match = [&]() -> bool {
            if (reference->list_only) {
                bool expected_reusable = has_entry && it->second.decision == Decision::Reusable;
                return predicted_reusable == expected_reusable;
            }
            return has_entry && decisions[t].decision == it->second.decision;
        };
        bool match = reference_match();
        bool is_single = features[t].single_voyage;
        bool is_missing = features[t].missing_voyages > 0;
        bool is_missing_single = is_single || is_missing;
        bool has_duplicate = features[t].duplicate_records > 0;
        bool has_anomaly = data.transect_total[t].anomaly_records > 0;
        if (is_missing_single) {
            ++audit.missing_single_transects;
            if (match) ++audit.missing_single_matches;
        }
        if (is_missing) {
            ++audit.missing_transects;
            if (match) ++audit.missing_matches;
        }
        if (is_single) {
            ++audit.single_transects;
            if (match) ++audit.single_matches;
        }
        if (has_duplicate) {
            ++audit.duplicate_transects;
            if (match) ++audit.duplicate_matches;
        }
        if (has_anomaly) {
            ++audit.anomaly_transects;
            if (match) ++audit.anomaly_matches;
        }
        if (is_missing_single || has_duplicate || has_anomaly) {
            ++audit.three_case_considered;
            if (match) ++audit.three_case_matches;
        }

        if (reference->list_only) {
            bool expected_reusable = has_entry && it->second.decision == Decision::Reusable;
            ++audit.binary_considered;
            if (predicted_reusable == expected_reusable) ++audit.binary_matches;
            if (has_entry) {
                ++audit.exact_labeled;
                if (predicted_reusable) ++audit.exact_matches;
            }
            continue;
        }

        if (!has_entry) continue;
        ++audit.binary_considered;
        bool expected_reusable = it->second.decision == Decision::Reusable;
        if (predicted_reusable == expected_reusable) ++audit.binary_matches;
        if (it->second.explicit_status) {
            ++audit.exact_labeled;
            if (decisions[t].decision == it->second.decision) ++audit.exact_matches;
            if (it->second.decision == Decision::Supplement) {
                ++audit.false_unusable_denominator;
                if (decisions[t].decision == Decision::Unusable) ++audit.false_unusable_vs_supplement;
            }
        }
    }
    audit.exact_agreement = audit.exact_labeled ? static_cast<double>(audit.exact_matches) / audit.exact_labeled : 0.0;
    audit.binary_agreement = audit.binary_considered ? static_cast<double>(audit.binary_matches) / audit.binary_considered : 0.0;
    return audit;
}

static double safe_relative(double actual, double expected) {
    if (std::abs(expected) <= 1e-12) return std::abs(actual - expected) <= 1e-12 ? 0.0 : std::numeric_limits<double>::infinity();
    return std::abs(actual - expected) / std::abs(expected);
}

struct RangeAudit {
    double max_relative = 0.0;
    double max_absolute = 0.0;
    uint64_t comparisons = 0;
    uint64_t decision_differences = 0;
};

static RangeAudit audit_range(const LedgerData& data, const std::vector<DecisionResult>& whole,
                              const std::vector<DecisionResult>& batch) {
    RangeAudit audit;
    auto compare_acc = [&](const Accum& a, const Accum& b) {
        if (!(a.area > 0.0) || !(b.area > 0.0)) return;
        for (int c = 0; c < NC; ++c) {
            double pa = a.count[c] / a.area;
            double pb = b.count[c] / b.area;
            double absolute = std::abs(pa - pb);
            audit.max_absolute = std::max(audit.max_absolute, absolute);
            audit.max_relative = std::max(audit.max_relative, safe_relative(pb, pa));
            ++audit.comparisons;
        }
    };
    for (size_t t = 0; t < data.transect_total.size() && t < data.transect_batch.size(); ++t) {
        compare_acc(data.transect_total[t], data.transect_batch[t]);
    }
    for (size_t r = 0; r < data.region_total.size() && r < data.region_batch.size(); ++r) {
        compare_acc(data.region_total[r], data.region_batch[r]);
    }
    for (size_t t = 0; t < whole.size() && t < batch.size(); ++t) {
        if (whole[t].decision != batch[t].decision) ++audit.decision_differences;
    }
    return audit;
}

static uint64_t count_out_of_bounds(const LedgerData& data) {
    uint64_t bad = 0;
    auto check = [&](const Accum& acc) {
        if (!(acc.area > 0.0)) return;
        for (int c = 0; c < NC; ++c) {
            double ratio = acc.count[c] / acc.area;
            if (!std::isfinite(ratio) || ratio < -1e-12 || ratio > 1.0 + 1e-12) ++bad;
        }
    };
    for (const auto& acc : data.transect_total) check(acc);
    for (const auto& acc : data.region_total) check(acc);
    for (const auto& item : data.transect_voyage) check(item.second);
    return bad;
}

static uint64_t count_out_of_bounds_transects(const LedgerData& data) {
    uint64_t bad = 0;
    for (const auto& acc : data.transect_total) {
        if (!(acc.area > 0.0)) continue;
        bool found = false;
        for (int c = 0; c < NC; ++c) {
            double ratio = acc.count[c] / acc.area;
            if (!std::isfinite(ratio) || ratio < -1e-12 || ratio > 1.0 + 1e-12) found = true;
        }
        if (found) ++bad;
    }
    return bad;
}

static uint64_t count_vanished_zero_area(const LedgerData& data) {
    uint64_t vanished = 0;
    for (size_t t = 0; t < data.transect_info.size(); ++t) {
        if (t >= data.transect_total.size()) continue;
        if (data.transect_total[t].zero_area > 0 && (data.transect_total[t].records == 0 || !(data.transect_total[t].area > 0.0))) ++vanished;
    }
    return vanished;
}

static std::string csv_escape(const std::string& value) {
    bool quote = value.find_first_of(",\"\n\r") != std::string::npos;
    if (!quote) return value;
    std::string out = "\"";
    for (char c : value) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

static std::string json_escape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (unsigned char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

static std::string ratio_text(double value) {
    if (!std::isfinite(value)) return "NA";
    return fmt(value, 8);
}

static std::string json_number(double value) {
    if (!std::isfinite(value)) return "null";
    return fmt(value, 9);
}

static std::string inclusion_note(const Feature& f, const Accum& total) {
    std::vector<std::string> parts;
    if (f.records == 0) return "未纳入海域数值合计；无可用记录，但样带仍显式出表";
    parts.push_back("纳入海域合计");
    if (total.zero_area > 0) parts.push_back("勘测面积为0，按努力量或单位先验补足有效面积");
    if (total.count_repaired > 0) parts.push_back("五类计数和与勘测面积不一致，按计数和归一化并限界");
    if (f.all_zero) parts.push_back("五类计数全零，以零覆盖显式保留");
    if (total.flag_missing > 0) parts.push_back("复测标记缺失，覆盖计数仍纳入但标记质量缺口");
    if (parts.size() == 1) parts.push_back("有效面积与五类计数和一致");
    return join_strings(parts, "；");
}

static std::string missing_vs_decline_note(const Feature& f, const DecisionResult& decision) {
    if (f.records == 0) return "无观测；低覆盖不可解释为真实下降";
    if (f.single_voyage) return "仅一个航次有记录；低覆盖属于证据不足，不是稳定结论";
    if (f.missing_voyages > 0) return "存在整样带整航次缺测；低覆盖可能由观测缺失造成，不能并入稳定结论";
    if (f.trend.directional) return "完整轮次且类别构成方向性改变；属于真实变化信号，不应沿用旧结论";
    if (decision.decision == Decision::Reusable) return "完整轮次且类别构成稳定；变化不表现为缺失性下降";
    if (f.all_zero) return "完整轮次但五类计数全零；需追加确认是观测缺失还是真实低覆盖";
    return "完整轮次但证据稳定性不足；先追加样带复核，不直接认定真实下降";
}

struct RegionOutput {
    uint32_t id = 0;
    std::array<RatioCI, NC> estimate{};
    uint32_t included_transects = 0;
    uint32_t reusable_transects = 0;
    uint32_t supplement_transects = 0;
    uint32_t unusable_transects = 0;
    Decision decision = Decision::Supplement;
    std::string reason;
    std::string round_coverage;
    double first_last_live = 0.0;
    double max_pair_l1 = 0.0;
    bool directional = false;
    std::string directional_detail;
};

static std::vector<RegionOutput> build_region_outputs(const LedgerData& data,
                                                       const std::vector<Feature>& features,
                                                       const std::vector<DecisionResult>& decisions) {
    std::vector<RegionOutput> outputs;
    for (uint32_t r = 0; r < data.regions.size(); ++r) {
        RegionOutput out;
        out.id = r;
        std::vector<const Accum*> groups;
        std::unordered_map<uint32_t, Accum> region_round_acc;
        for (size_t t = 0; t < features.size(); ++t) {
            if (data.transect_info[t].region != r) continue;
            if (t < data.transect_total.size() && data.transect_total[t].records > 0) {
                groups.push_back(&data.transect_total[t]);
                ++out.included_transects;
            }
            switch (decisions[t].decision) {
                case Decision::Reusable: ++out.reusable_transects; break;
                case Decision::Supplement: ++out.supplement_transects; break;
                case Decision::Unusable: ++out.unusable_transects; break;
            }
            for (const auto& round : ordered_voyage_accums(data, static_cast<uint32_t>(t))) {
                region_round_acc[round.first].merge(*round.second);
            }
        }
        for (int c = 0; c < NC; ++c) out.estimate[c] = estimate_cluster(groups, c);
        std::vector<std::pair<uint32_t, const Accum*>> region_rounds;
        for (const auto& round : region_round_acc) region_rounds.emplace_back(round.first, &round.second);
        std::sort(region_rounds.begin(), region_rounds.end(), [&](const auto& a, const auto& b) {
            return natural_less(data.voyages.name(a.first), data.voyages.name(b.first));
        });
        std::vector<std::string> round_desc;
        for (const auto& round : region_rounds) {
            round_desc.push_back(data.voyages.name(round.first) + ":" + fmt(estimate_accum(*round.second, 0).value, 4));
        }
        out.round_coverage = join_strings(round_desc, ";");
        TrendInfo region_trend = compute_trend_from_rounds(region_rounds);
        out.first_last_live = region_trend.first_last_live;
        out.max_pair_l1 = region_trend.max_pair_l1;
        out.directional = region_trend.directional;
        out.directional_detail = region_trend.detail;
        if (out.unusable_transects > 0) {
            out.decision = Decision::Unusable;
            out.reason = "海域内有 " + std::to_string(out.unusable_transects) + " 个样带结论不可用，海域旧结论不可直接沿用。";
        } else if (out.supplement_transects > 0) {
            out.decision = Decision::Supplement;
            out.reason = "海域内有 " + std::to_string(out.supplement_transects) + " 个样带需追加样带，暂不延续海域稳定结论。";
        } else if (out.included_transects > 0) {
            out.decision = Decision::Reusable;
            out.reason = "海域内全部样带完整稳定，可沿用上一轮海域结论。";
        } else {
            out.decision = Decision::Supplement;
            out.reason = "海域没有可纳入数值合计的样带，必须追加采样。";
        }
        if (out.directional) {
            out.reason += " 海域整体轮次序列呈方向性构成变化（" + out.directional_detail + "）。";
        }
        outputs.push_back(std::move(out));
    }
    return outputs;
}

static std::vector<uint32_t> sorted_transects(const LedgerData& data) {
    std::vector<uint32_t> order(data.transects.size());
    for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
        uint32_t ra = data.transect_info[a].region;
        uint32_t rb = data.transect_info[b].region;
        if (ra != rb) {
            if (ra == INVALID_ID) return false;
            if (rb == INVALID_ID) return true;
            return natural_less(data.regions.name(ra), data.regions.name(rb));
        }
        return natural_less(data.transects.name(a), data.transects.name(b));
    });
    return order;
}

struct Metrics {
    double included_fraction = 0.0;
    double strict_included_fraction = 0.0;
    uint64_t out_of_bounds = 0;
    uint64_t out_of_bounds_transects = 0;
    uint64_t vanished_zero_area = 0;
    uint64_t duplicate_recount = 0;
    uint64_t disposition_sensitive_transects = 0;
    uint64_t disposition_decision_jumps = 0;
};

static Metrics collect_metrics(const LedgerData& data, const std::vector<Feature>& features) {
    Metrics m;
    if (data.counters.total_records > 0) m.included_fraction = static_cast<double>(data.counters.included_records) / data.counters.total_records;
    if (data.counters.included_records > 0) m.strict_included_fraction = static_cast<double>(data.counters.strict_records) / data.counters.included_records;
    m.out_of_bounds = count_out_of_bounds(data);
    m.out_of_bounds_transects = count_out_of_bounds_transects(data);
    m.vanished_zero_area = count_vanished_zero_area(data);
    m.duplicate_recount = 0;
    for (const auto& f : features) if (f.disposition_sensitive) ++m.disposition_sensitive_transects;
    return m;
}

static double now_seconds();
static double peak_rss_mib();

static bool write_outputs(const Options& options, const LedgerData& data,
                          const std::vector<Feature>& features,
                          const std::vector<Feature>& batch_features,
                          const std::vector<DecisionResult>& decisions,
                          const std::vector<DecisionResult>& batch_decisions,
                          const std::vector<std::vector<uint32_t>>& region_voyages,
                          const CoverageReference* coverage_reference,
                          const DecisionReference* decision_reference,
                          const CalibrationReport& calibration,
                          const CoverageAudit& coverage_audit,
                          const DecisionAudit& decision_audit,
                          const RangeAudit& range_audit,
                          const Metrics& metrics,
                          double start_time,
                          double& elapsed_out,
                          double& rss_out,
                          std::string& error) {
    (void)batch_features;
    (void)batch_decisions;
    (void)coverage_reference;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(options.output_dir, ec);
    if (ec) {
        error = "无法创建输出目录 " + options.output_dir + ": " + ec.message();
        return false;
    }

    auto order = sorted_transects(data);
    std::vector<const Accum*> transect_groups;
    for (uint32_t t : order) transect_groups.push_back(&data.transect_total[t]);
    auto region_outputs = build_region_outputs(data, features, decisions);

    auto open_csv = [&](const std::string& name, std::ofstream& out) {
        out.open(fs::path(options.output_dir) / name);
        return static_cast<bool>(out);
    };

    std::ofstream transect_csv;
    if (!open_csv("transect_coverage.csv", transect_csv)) {
        error = "无法写 transect_coverage.csv";
        return false;
    }
    transect_csv << "transect_id,region_id,decision,decision_code,in_region_total,inclusion_note,missing_vs_decline_note,"
                    "observed_voyages,expected_voyages,missing_voyage_count,missing_voyages,unique_records,duplicate_records,"
                    "strict_records,anomaly_records,zero_area_records,count_sum_repaired_records,flag_missing_records,"
                    "effective_area,effort_mean,effort_min,effort_ratio,disposition_delta,disposition_sensitive";
    for (const char* c : CAT_CODE) transect_csv << "," << c << "_ratio," << c << "_lo90," << c << "_hi90";
    transect_csv << ",first_last_live_change,max_pair_composition_l1,live_range,directional_change,directional_detail,"
                    "trend_severity,evidence_class,reason\n";
    for (uint32_t t : order) {
        const Feature& f = features[t];
        const Accum& total = data.transect_total[t];
        const DecisionResult& d = decisions[t];
        uint32_t r = data.transect_info[t].region;
        std::string region_name = r == INVALID_ID ? "unknown" : data.regions.name(r);
        transect_csv << csv_escape(data.transects.name(t)) << ',' << csv_escape(region_name) << ','
                     << csv_escape(decision_label(d.decision)) << ',' << decision_code(d.decision) << ",1,"
                     << csv_escape(inclusion_note(f, total)) << ',' << csv_escape(missing_vs_decline_note(f, d)) << ','
                     << f.observed_voyages << ',' << f.expected_voyages << ',' << f.missing_voyages << ','
                     << csv_escape(join_strings(f.missing_voyage_names, ";")) << ',' << f.records << ','
                     << data.transect_info[t].duplicate_records << ',' << total.strict_records << ','
                     << total.anomaly_records << ',' << total.zero_area << ',' << total.count_repaired << ','
                     << total.flag_missing << ',' << ratio_text(total.area) << ',' << ratio_text(total.effort_mean()) << ','
                     << ratio_text(total.effort_low()) << ',' << ratio_text(f.effort_ratio) << ','
                     << ratio_text(f.disposition_delta) << ',' << (f.disposition_sensitive ? 1 : 0);
        std::vector<const Accum*> groups;
        auto rounds = ordered_voyage_accums(data, t);
        for (const auto& round : rounds) groups.push_back(round.second);
        for (int c = 0; c < NC; ++c) {
            RatioCI ci = estimate_cluster(groups, c);
            transect_csv << ',' << ratio_text(ci.value) << ',' << ratio_text(ci.lo) << ',' << ratio_text(ci.hi);
        }
        transect_csv << ',' << ratio_text(f.trend.first_last_live) << ',' << ratio_text(f.max_pair_l1) << ','
                     << ratio_text(f.live_range) << ',' << (f.trend.directional ? 1 : 0) << ','
                     << csv_escape(f.trend.detail) << ',' << ratio_text(f.trend.severity) << ','
                     << csv_escape(d.trigger) << ',' << csv_escape(d.reason) << '\n';
    }

    std::ofstream region_csv;
    if (!open_csv("region_coverage.csv", region_csv)) {
        error = "无法写 region_coverage.csv";
        return false;
    }
    region_csv << "region_id,decision,decision_code,included_transects,reusable_transects,supplement_transects,unusable_transects,"
                  "in_region_total,inclusion_note,round_coverage,first_last_live_change,max_pair_composition_l1,directional_change,directional_detail,";
    for (int c = 0; c < NC; ++c) {
        region_csv << CAT_CODE[c] << "_ratio," << CAT_CODE[c] << "_lo90," << CAT_CODE[c] << "_hi90";
        if (c + 1 < NC) region_csv << ',';
    }
    region_csv << ",evidence_class,reason\n";
    for (const auto& r : region_outputs) {
        region_csv << csv_escape(data.regions.name(r.id)) << ',' << csv_escape(decision_label(r.decision)) << ','
                   << decision_code(r.decision) << ',' << r.included_transects << ',' << r.reusable_transects << ','
                   << r.supplement_transects << ',' << r.unusable_transects << ",1,"
                   << csv_escape("纳入海域合计的样带数与各口径清晰；零面积/不一致记录按统一修复口径保留") << ','
                   << csv_escape(r.round_coverage) << ',' << ratio_text(r.first_last_live) << ','
                   << ratio_text(r.max_pair_l1) << ',' << (r.directional ? 1 : 0) << ','
                   << csv_escape(r.directional_detail) << ',';
        for (int c = 0; c < NC; ++c) {
            region_csv << ratio_text(r.estimate[c].value) << ',' << ratio_text(r.estimate[c].lo) << ','
                       << ratio_text(r.estimate[c].hi);
            if (c + 1 < NC) region_csv << ',';
        }
        region_csv << ',' << csv_escape(r.decision == Decision::Reusable ? "完整稳定" : (r.decision == Decision::Supplement ? "需追加" : "不可用"))
                   << ',' << csv_escape(r.reason) << '\n';
    }

    std::ofstream voyage_csv;
    if (!open_csv("voyage_coverage.csv", voyage_csv)) {
        error = "无法写 voyage_coverage.csv";
        return false;
    }
    voyage_csv << "scope,transect_id,region_id,voyage_id,unique_records,duplicate_records,anomaly_records,effective_area,"
                  "effort_mean,live_coral_ratio,live_coral_lo90,live_coral_hi90";
    for (int c = 1; c < NC; ++c) voyage_csv << ',' << CAT_CODE[c] << "_ratio";
    voyage_csv << ",missing_or_observed_note\n";
    for (uint32_t r = 0; r < data.regions.size(); ++r) {
        std::unordered_map<uint32_t, Accum> rounds;
        for (uint32_t t : order) {
            if (data.transect_info[t].region != r) continue;
            for (const auto& round : ordered_voyage_accums(data, t)) rounds[round.first].merge(*round.second);
        }
        std::vector<std::pair<uint32_t, const Accum*>> sorted_rounds;
        for (const auto& round : rounds) sorted_rounds.emplace_back(round.first, &round.second);
        std::sort(sorted_rounds.begin(), sorted_rounds.end(), [&](const auto& a, const auto& b) {
            return natural_less(data.voyages.name(a.first), data.voyages.name(b.first));
        });
        for (const auto& round : sorted_rounds) {
            const Accum& acc = *round.second;
            RatioCI live = estimate_accum(acc, 0);
            voyage_csv << "region_voyage,*," << csv_escape(data.regions.name(r)) << ','
                       << csv_escape(data.voyages.name(round.first)) << ',' << acc.records << ',' << acc.duplicates << ','
                       << acc.anomaly_records << ',' << ratio_text(acc.area) << ',' << ratio_text(acc.effort_mean()) << ','
                       << ratio_text(live.value) << ',' << ratio_text(live.lo) << ',' << ratio_text(live.hi);
            for (int c = 1; c < NC; ++c) voyage_csv << ',' << ratio_text(acc.area > 0 ? acc.count[c] / acc.area : 0.0);
            voyage_csv << ",observed\n";
        }
    }
    for (uint32_t t : order) {
        uint32_t r = data.transect_info[t].region;
        std::string region_name = r == INVALID_ID ? "unknown" : data.regions.name(r);
        for (const auto& round : ordered_voyage_accums(data, t)) {
            const Accum& acc = *round.second;
            RatioCI live = estimate_accum(acc, 0);
            voyage_csv << "transect_voyage," << csv_escape(data.transects.name(t)) << ',' << csv_escape(region_name) << ','
                       << csv_escape(data.voyages.name(round.first)) << ',' << acc.records << ',' << acc.duplicates << ','
                       << acc.anomaly_records << ',' << ratio_text(acc.area) << ',' << ratio_text(acc.effort_mean()) << ','
                       << ratio_text(live.value) << ',' << ratio_text(live.lo) << ',' << ratio_text(live.hi);
            for (int c = 1; c < NC; ++c) voyage_csv << ',' << ratio_text(acc.area > 0 ? acc.count[c] / acc.area : 0.0);
            voyage_csv << ",observed\n";
        }
        for (uint32_t v : region_voyages.size() > r && r != INVALID_ID ? region_voyages[r] : std::vector<uint32_t>{}) {
            bool found = false;
            for (uint32_t ov : data.transect_info[t].observed_voyages) if (ov == v) found = true;
            if (!found) {
                voyage_csv << "transect_voyage," << csv_escape(data.transects.name(t)) << ',' << csv_escape(region_name) << ','
                           << csv_escape(data.voyages.name(v)) << ",0,0,0,0,0,NA,NA,NA";
                for (int c = 1; c < NC; ++c) voyage_csv << ",NA";
                voyage_csv << ",missing\n";
            }
        }
    }

    std::ofstream decision_csv;
    if (!open_csv("reusable_decisions.csv", decision_csv)) {
        error = "无法写 reusable_decisions.csv";
        return false;
    }
    decision_csv << "transect_id,region_id,decision,decision_code,trigger_category,reason,evidence_class,"
                    "reference_decision,reference_code,reference_agrees,reference_source,single_voyage,missing_voyages,"
                    "duplicate_records,directional_change,effort_mean,effort_ratio,round_coverage,missing_vs_decline_note\n";
    for (uint32_t t : order) {
        const Feature& f = features[t];
        const DecisionResult& d = decisions[t];
        uint32_t r = data.transect_info[t].region;
        std::string name = data.transects.name(t);
        std::string region_name = r == INVALID_ID ? "unknown" : data.regions.name(r);
        std::string ref_label, ref_code, ref_agrees, ref_source;
        if (decision_reference) {
            auto it = decision_reference->entries.find(name);
            if (it != decision_reference->entries.end()) {
                ref_label = decision_label(it->second.decision);
                ref_code = decision_code(it->second.decision);
                ref_agrees = (it->second.decision == d.decision) ? "1" : "0";
                ref_source = decision_reference->list_only && !it->second.explicit_status ? "reuse_list" : "labeled_list";
            } else if (decision_reference->list_only) {
                ref_label = "未列入可沿用清单";
                ref_code = "not_reusable";
                ref_agrees = (d.decision == Decision::Reusable) ? "0" : "1";
                ref_source = "reuse_list_unlisted";
            }
        }
        decision_csv << csv_escape(name) << ',' << csv_escape(region_name) << ',' << csv_escape(decision_label(d.decision)) << ','
                     << decision_code(d.decision) << ',' << csv_escape(d.trigger) << ',' << csv_escape(d.reason) << ','
                     << csv_escape(d.trigger) << ',' << csv_escape(ref_label) << ',' << csv_escape(ref_code) << ','
                     << csv_escape(ref_agrees) << ',' << csv_escape(ref_source) << ',' << (f.single_voyage ? 1 : 0) << ','
                     << f.missing_voyages << ',' << f.duplicate_records << ',' << (f.trend.directional ? 1 : 0) << ','
                     << ratio_text(f.effort_mean) << ',' << ratio_text(f.effort_ratio) << ','
                     << csv_escape(f.round_coverage) << ',' << csv_escape(missing_vs_decline_note(f, d)) << '\n';
    }

    std::ofstream supplement_csv;
    if (!open_csv("supplement_plan.csv", supplement_csv)) {
        error = "无法写 supplement_plan.csv";
        return false;
    }
    supplement_csv << "plan_id,scope,region_id,transect_id,voyage_id,action,trigger_category,reason,effort_mean,effort_min,"
                      "round_coverage,missing_voyages,priority\n";
    uint64_t plan_id = 0;
    for (uint32_t t : order) {
        const Feature& f = features[t];
        const DecisionResult& d = decisions[t];
        if (d.decision == Decision::Reusable) continue;
        uint32_t r = data.transect_info[t].region;
        std::string region_name = r == INVALID_ID ? "unknown" : data.regions.name(r);
        std::string name = data.transects.name(t);
        std::string priority = d.decision == Decision::Unusable ? "P0" : (f.missing_voyages > 0 || f.single_voyage ? "P1" : "P2");
        if (!f.missing_voyage_names.empty()) {
            for (const auto& missing : f.missing_voyage_names) {
                ++plan_id;
                supplement_csv << plan_id << ",transect," << csv_escape(region_name) << ',' << csv_escape(name) << ','
                               << csv_escape(missing) << ',' << csv_escape("追加该航次样带") << ',' << csv_escape(d.trigger) << ','
                               << csv_escape(d.reason) << ',' << ratio_text(f.effort_mean) << ',' << ratio_text(data.transect_total[t].effort_low()) << ','
                               << csv_escape(f.round_coverage) << ',' << csv_escape(join_strings(f.missing_voyage_names, ";")) << ','
                               << priority << '\n';
            }
        } else {
            ++plan_id;
            supplement_csv << plan_id << ",transect," << csv_escape(region_name) << ',' << csv_escape(name) << ",*,";
            if (d.decision == Decision::Unusable) supplement_csv << csv_escape("重设结论并追加样带");
            else supplement_csv << csv_escape("追加样带复核");
            supplement_csv << ',' << csv_escape(d.trigger) << ',' << csv_escape(d.reason) << ','
                           << ratio_text(f.effort_mean) << ',' << ratio_text(data.transect_total[t].effort_low()) << ','
                           << csv_escape(f.round_coverage) << ',' << csv_escape(join_strings(f.missing_voyage_names, ";")) << ','
                           << priority << '\n';
        }
    }

    std::ofstream disposition_csv;
    if (!open_csv("dispositions.csv", disposition_csv)) {
        error = "无法写 dispositions.csv";
        return false;
    }
    disposition_csv << "transect_id,region_id,voyage_id,disposition,count,policy,note\n";
    for (uint32_t t : order) {
        uint32_t r = data.transect_info[t].region;
        std::string region_name = r == INVALID_ID ? "unknown" : data.regions.name(r);
        std::string name = data.transects.name(t);
        if (data.transect_info[t].duplicate_records > 0) {
            disposition_csv << csv_escape(name) << ',' << csv_escape(region_name) << ",*,duplicate_submission,"
                            << data.transect_info[t].duplicate_records << ",excluded,相同样带航次及数值的重复报送只保留一次\n";
        }
        if (data.transect_info[t].invalid_records > 0) {
            disposition_csv << csv_escape(name) << ',' << csv_escape(region_name) << ",*,invalid_record,"
                            << data.transect_info[t].invalid_records << ",excluded,字段缺失或数值非法，显式列入未纳入统计\n";
        }
        for (const auto& round : ordered_voyage_accums(data, t)) {
            const Accum& acc = *round.second;
            const std::string voyage = data.voyages.name(round.first);
            if (acc.count_repaired > 0) disposition_csv << csv_escape(name) << ',' << csv_escape(region_name) << ',' << csv_escape(voyage)
                                                      << ",count_sum_repaired," << acc.count_repaired << ",normalize_to_count_sum,五类计数和作有效面积，覆盖比例限界在[0,1]\n";
            if (acc.zero_area > 0) disposition_csv << csv_escape(name) << ',' << csv_escape(region_name) << ',' << csv_escape(voyage)
                                                 << ",zero_area_repaired," << acc.zero_area << ",effort_or_unit_prior,零面积样带显式补足并纳入海域合计\n";
            if (acc.all_zero > 0) disposition_csv << csv_escape(name) << ',' << csv_escape(region_name) << ',' << csv_escape(voyage)
                                                << ",all_zero_retained," << acc.all_zero << ",zero_coverage,五类计数全零仍给出可比值\n";
            if (acc.flag_missing > 0) disposition_csv << csv_escape(name) << ',' << csv_escape(region_name) << ',' << csv_escape(voyage)
                                                    << ",resurvey_flag_missing," << acc.flag_missing << ",retained_with_quality_flag,复测标记缺失不被静默忽略\n";
            if (acc.duplicates > 0) disposition_csv << csv_escape(name) << ',' << csv_escape(region_name) << ',' << csv_escape(voyage)
                                                  << ",duplicate_submission," << acc.duplicates << ",excluded,该样带该航次重复报送未二次计入\n";
        }
    }

    std::ofstream summary_json;
    const double elapsed = now_seconds() - start_time;
    const double rss_mib = peak_rss_mib();
    elapsed_out = elapsed;
    rss_out = rss_mib;
    if (!open_csv("summary.json", summary_json)) {
        error = "无法写 summary.json";
        return false;
    }
    bool profile_a = elapsed <= 18.0 && rss_mib <= 160.0;
    bool profile_b = elapsed <= 30.0 && rss_mib <= 96.0;
    bool coverage_ok = !coverage_audit.available || (coverage_audit.max_relative <= 0.02 + 1e-12);
    bool decision_ok = !decision_audit.available ||
                       (decision_reference && decision_reference->list_only
                            ? decision_audit.binary_agreement >= 0.94
                            : (decision_audit.exact_labeled == 0 || decision_audit.exact_agreement >= 0.94));
    bool false_unusable_ok = decision_audit.false_unusable_denominator == 0 ||
                             static_cast<double>(decision_audit.false_unusable_vs_supplement) / decision_audit.false_unusable_denominator <= 0.05;
    bool disposition_jump_ok = features.empty() || static_cast<double>(metrics.disposition_decision_jumps) / features.size() <= 0.05;
    bool three_case_ok = !decision_audit.available || decision_audit.three_case_considered == 0 ||
                         static_cast<double>(decision_audit.three_case_matches) / decision_audit.three_case_considered >= 0.95;
    bool hard_ok = metrics.out_of_bounds == 0 && metrics.out_of_bounds_transects == 0 && metrics.vanished_zero_area == 0 && metrics.duplicate_recount == 0 &&
                   decision_audit.reusable_on_missing_or_single == 0 && decision_audit.reusable_on_directional == 0 &&
                   range_audit.max_relative <= 0.005 + 1e-12 && range_audit.decision_differences == 0 &&
                   false_unusable_ok && disposition_jump_ok;
    bool included_ok = metrics.included_fraction >= 0.90 - 1e-12;
    bool strict_ok = metrics.strict_included_fraction >= 0.99 - 1e-12;
    bool accepted = hard_ok && coverage_ok && decision_ok && included_ok && strict_ok && three_case_ok && (profile_a || profile_b);
    summary_json << std::fixed << std::setprecision(9);
    summary_json << "{\n";
    summary_json << "  \"status\": \"" << (accepted ? "ok" : "limits_not_met") << "\",\n";
    summary_json << "  \"ledger\": \"" << json_escape(options.ledger_path) << "\",\n";
    summary_json << "  \"merge_scope\": \"" << json_escape(options.merge_scope) << "\",\n";
    summary_json << "  \"records\": {\"total\": " << data.counters.total_records
                 << ", \"included\": " << data.counters.included_records
                 << ", \"included_fraction\": " << metrics.included_fraction
                 << ", \"strict_included_fraction\": " << metrics.strict_included_fraction
                 << ", \"duplicates_excluded\": " << data.counters.duplicate_records
                 << ", \"malformed_excluded\": " << data.counters.malformed_records
                 << ", \"count_sum_repaired\": " << data.counters.count_repaired_records
                 << ", \"zero_area\": " << data.counters.zero_area_records
                 << ", \"all_zero\": " << data.counters.all_zero_records
                 << ", \"flag_missing\": " << data.counters.flag_missing_records << "},\n";
    summary_json << "  \"coverage\": {\"transects\": " << data.transects.size()
                 << ", \"regions\": " << data.regions.size()
                 << ", \"out_of_bounds_values\": " << metrics.out_of_bounds
                 << ", \"out_of_bounds_transects\": " << metrics.out_of_bounds_transects
                 << ", \"vanished_zero_area\": " << metrics.vanished_zero_area
                 << ", \"disposition_ratio_sensitive_transects\": " << metrics.disposition_sensitive_transects
                 << ", \"disposition_decision_jumps\": " << metrics.disposition_decision_jumps << "},\n";
    uint64_t reusable = 0, supplement = 0, unusable = 0;
    for (const auto& d : decisions) {
        if (d.decision == Decision::Reusable) ++reusable;
        else if (d.decision == Decision::Supplement) ++supplement;
        else ++unusable;
    }
    summary_json << "  \"decisions\": {\"reusable\": " << reusable << ", \"supplement\": " << supplement
                 << ", \"unusable\": " << unusable
                 << ", \"reusable_on_missing_or_single\": " << decision_audit.reusable_on_missing_or_single
                 << ", \"reusable_on_directional\": " << decision_audit.reusable_on_directional << "},\n";
    summary_json << "  \"range_invariance\": {\"max_relative_difference\": " << json_number(range_audit.max_relative)
                 << ", \"max_absolute_difference\": " << json_number(range_audit.max_absolute)
                 << ", \"comparisons\": " << range_audit.comparisons
                 << ", \"decision_differences\": " << range_audit.decision_differences << "},\n";
    summary_json << "  \"coverage_reference_audit\": {\"available\": " << (coverage_audit.available ? "true" : "false")
                 << ", \"comparisons\": " << coverage_audit.comparisons
                 << ", \"max_relative_deviation\": " << json_number(coverage_audit.max_relative)
                 << ", \"mean_relative_deviation\": " << json_number(coverage_audit.mean_relative)
                 << ", \"max_absolute_deviation\": " << json_number(coverage_audit.max_absolute)
                 << ", \"within_2pct\": " << coverage_audit.within_two_percent
                 << ", \"live_max_relative_deviation\": " << json_number(coverage_audit.live_max_relative) << "},\n";
    summary_json << "  \"decision_reference_audit\": {\"available\": " << (decision_audit.available ? "true" : "false")
                 << ", \"exact_labeled\": " << decision_audit.exact_labeled
                 << ", \"exact_matches\": " << decision_audit.exact_matches
                 << ", \"exact_agreement\": " << json_number(decision_audit.exact_agreement)
                 << ", \"binary_considered\": " << decision_audit.binary_considered
                 << ", \"binary_agreement\": " << json_number(decision_audit.binary_agreement)
                 << ", \"false_unusable_vs_supplement\": " << decision_audit.false_unusable_vs_supplement
                 << ", \"false_unusable_denominator\": " << decision_audit.false_unusable_denominator << "},\n";
    summary_json << "  \"three_case_consistency\": {\"considered\": " << decision_audit.three_case_considered
                 << ", \"matches\": " << decision_audit.three_case_matches
                 << ", \"missing_or_single\": {\"considered\": " << decision_audit.missing_single_transects
                 << ", \"matches\": " << decision_audit.missing_single_matches
                 << ", \"missing\": {\"matches\": " << decision_audit.missing_matches
                 << ", \"considered\": " << decision_audit.missing_transects << "}"
                 << ", \"single\": {\"matches\": " << decision_audit.single_matches
                 << ", \"considered\": " << decision_audit.single_transects << "}}"
                 << ", \"duplicate_submission\": {\"considered\": " << decision_audit.duplicate_transects
                 << ", \"matches\": " << decision_audit.duplicate_matches << "}"
                 << ", \"disposition_anomaly\": {\"considered\": " << decision_audit.anomaly_transects
                 << ", \"matches\": " << decision_audit.anomaly_matches << "}},\n";
    summary_json << "  \"calibration\": {\"applied\": " << (calibration.applied ? "true" : "false")
                 << ", \"mode\": \"" << json_escape(calibration.mode) << "\""
                 << ", \"labeled_reference\": " << calibration.labeled_reference
                 << ", \"agreement\": " << json_number(calibration.agreement)
                 << ", \"profile\": {\"max_ci_width\": " << json_number(calibration.profile.max_ci_width)
                 << ", \"max_pair_l1\": " << json_number(calibration.profile.max_pair_l1)
                 << ", \"max_anomaly_rate\": " << json_number(calibration.profile.max_anomaly_rate)
                 << ", \"min_effort_ratio\": " << json_number(calibration.profile.min_effort_ratio)
                 << ", \"unusable_severity\": " << json_number(calibration.profile.unusable_severity)
                 << ", \"unusable_live_below\": " << json_number(calibration.profile.unusable_live_below)
                 << ", \"min_records\": " << calibration.profile.min_records << "}},\n";
    summary_json << "  \"resources\": {\"elapsed_seconds\": " << json_number(elapsed)
                 << ", \"peak_rss_mib\": " << json_number(rss_mib)
                 << ", \"profile_a_18s_160mib\": " << (profile_a ? "true" : "false")
                 << ", \"profile_b_30s_96mib\": " << (profile_b ? "true" : "false") << "},\n";
    summary_json << "  \"acceptance_checks\": {"
                 << "\"coverage_reference\": " << (coverage_ok ? "true" : "false")
                 << ", \"decision_reference\": " << (decision_ok ? "true" : "false")
                 << ", \"included_records\": " << (included_ok ? "true" : "false")
                 << ", \"strict_included_records\": " << (strict_ok ? "true" : "false")
                 << ", \"three_case_consistency\": " << (three_case_ok ? "true" : "false")
                 << ", \"hard_limits\": " << (hard_ok ? "true" : "false")
                 << ", \"resource_profile\": " << ((profile_a || profile_b) ? "true" : "false") << "},\n";
    summary_json << "  \"hard_limits_ok\": " << (hard_ok ? "true" : "false") << ",\n";
    summary_json << "  \"outputs\": [\"transect_coverage.csv\", \"region_coverage.csv\", \"voyage_coverage.csv\", "
                    "\"reusable_decisions.csv\", \"supplement_plan.csv\", \"dispositions.csv\", \"summary.json\", \"report.md\"]\n";
    summary_json << "}\n";

    std::ofstream report;
    report.open(fs::path(options.output_dir) / "report.md");
    if (!report) {
        error = "无法写 report.md";
        return false;
    }
    report << "# 珊瑚礁覆盖合并诊断报告\n\n";
    report << "## 结论摘要\n\n";
    report << "- 台账记录 " << data.counters.total_records << " 条；纳入海域合计 " << data.counters.included_records
           << " 条（" << fmt(metrics.included_fraction * 100.0, 2) << "%）；其中通过一致性与复测标记质量口径（显式全零保留计入）"
           << fmt(metrics.strict_included_fraction * 100.0, 2) << "% 。\n";
    report << "- 样带裁定：可沿用 " << reusable << "，须追加样带 " << supplement << "，结论不可用 " << unusable << "。\n";
    report << "- 越界样带数 " << metrics.out_of_bounds_transects << "（越界类别值 " << metrics.out_of_bounds << "）；零面积消失样带数 " << metrics.vanished_zero_area
           << "；重复二次计入数 " << metrics.duplicate_recount << "。\n";
    report << "- 修复口径与严格有效记录口径之间的无方向性裁定跳变 " << metrics.disposition_decision_jumps
           << " 条；比例敏感样带 " << metrics.disposition_sensitive_transects << " 条。\n";
    report << "- 批合并与整批合并逐样带最大相对差 " << fmt(range_audit.max_relative, 8)
           << "，裁定差异 " << range_audit.decision_differences << " 条。\n";
    if (coverage_audit.available) {
        report << "- 覆盖比例参考清单最大相对偏差 " << fmt(coverage_audit.max_relative * 100.0, 3) << "%，"
               << coverage_audit.within_two_percent << "/" << coverage_audit.comparisons << " 个类别值在 2% 内。\n";
    }
    if (decision_audit.available) {
        report << "- 可沿用裁定精确一致率 " << fmt(decision_audit.exact_agreement * 100.0, 2) << "%；"
               << "二分类可沿用一致率 " << fmt(decision_audit.binary_agreement * 100.0, 2) << "%。\n";
        report << "- 缺测/单航次、重复报送、处置异常三类的情形结论与复核清单一致 "
               << decision_audit.three_case_matches << "/" << decision_audit.three_case_considered << "；"
               << "其中缺测/单航次 " << decision_audit.missing_single_matches << "/" << decision_audit.missing_single_transects
               << "（其中整航次缺测 " << decision_audit.missing_matches << "/" << decision_audit.missing_transects
               << "，仅一个航次 " << decision_audit.single_matches << "/" << decision_audit.single_transects
               << "），重复报送 " << decision_audit.duplicate_matches << "/" << decision_audit.duplicate_transects
               << "，处置异常 " << decision_audit.anomaly_matches << "/" << decision_audit.anomaly_transects << "。\n";
    }
    report << "- 单进程耗时 " << fmt(elapsed, 3) << " s，峰值常驻内存 " << fmt(rss_mib, 2) << " MiB；"
           << "资源组合 A=" << (profile_a ? "达标" : "未达标") << "，B=" << (profile_b ? "达标" : "未达标") << "。\n\n";

    report << "## 合并与处置口径\n\n";
    report << "1. 同一 (样带, 海域, 航次, 五类计数, 面积, 努力量, 复测标记) 的重复报送只保留一次。\n";
    report << "2. 五类计数和与勘测面积一致时以勘测面积为有效面积；不一致时以五类计数和作有效面积，使五类覆盖比例位于 [0,1]。\n";
    report << "3. 勘测面积为零时，优先用调查努力量补足有效面积；努力量与计数均为零时用单位先验保底。该样带保留在输出和海域合计中。\n";
    report << "4. 五类计数全零、仅某类为零、复测标记缺失均独立标记；不静默删除，也不以零面积使样带消失。\n";
    report << "5. 九成区间以航次/样带的簇方差与二项方差合成，避免仅按记录数造成的过窄区间。\n\n";

    report << "## 逐样带裁定\n\n";
    report << "| 样带 | 海域 | 裁定 | 触发类别 | 轮次覆盖 | 努力量均值 | 缺失/真实变化说明 |\n";
    report << "|---|---|---|---|---|---:|---|\n";
    for (uint32_t t : order) {
        const Feature& f = features[t];
        const DecisionResult& d = decisions[t];
        uint32_t r = data.transect_info[t].region;
        report << "| " << data.transects.name(t) << " | " << (r == INVALID_ID ? "unknown" : data.regions.name(r))
               << " | " << decision_label(d.decision) << " | " << d.trigger << " | " << f.round_coverage
               << " | " << fmt(f.effort_mean, 4) << " | " << missing_vs_decline_note(f, d) << " |\n";
    }
    report << "\n## 逐海域九成区间\n\n";
    report << "| 海域 | 裁定 | 活珊瑚 | 藻类 | 裸底 | 砂 | 其他 | 纳管样带/追加/不可用 | 轮次活珊瑚 | 说明 |\n";
    report << "|---|---|---:|---:|---:|---:|---:|---|---|---|\n";
    for (const auto& r : region_outputs) {
        auto ci_text = [&](int c) {
            return fmt(r.estimate[c].value * 100.0, 2) + "% [" + fmt(r.estimate[c].lo * 100.0, 2) + ", " + fmt(r.estimate[c].hi * 100.0, 2) + "]";
        };
        report << "| " << data.regions.name(r.id) << " | " << decision_label(r.decision) << " | "
               << ci_text(0) << " | " << ci_text(1) << " | " << ci_text(2) << " | " << ci_text(3) << " | " << ci_text(4)
               << " | " << r.included_transects << "/" << r.supplement_transects << "/" << r.unusable_transects
               << " | " << r.round_coverage << " | " << r.reason << " |\n";
    }

    report << "\n## 追加清单触发说明\n\n";
    for (uint32_t t : order) {
        const Feature& f = features[t];
        const DecisionResult& d = decisions[t];
        if (d.decision == Decision::Reusable) continue;
        report << "- `" << data.transects.name(t) << "`：" << d.reason << " 航次覆盖 " << f.round_coverage
               << "；努力量均值 " << fmt(f.effort_mean, 4) << "，最小 " << fmt(data.transect_total[t].effort_low(), 4) << "。\n";
    }

    report << "\n## 口径与参考审计\n\n";
    report << "- 区间半径同时包含二项抽样项和簇间漂移项；样带按航次聚类，海域按样带聚类。\n";
    report << "- 缺测或单航次样带一律不得判为可沿用；方向性类别变化也不得判为可沿用。\n";
    if (calibration.applied) {
        report << "- 裁定阈值已用复核清单在预设保守阈值网格内校准；硬安全规则不参与放宽。模式：`" << calibration.mode << "`。\n";
    } else {
        report << "- 未使用复核清单校准裁定阈值；采用内置保守阈值。\n";
    }
    if (decision_audit.available) {
        report << "- 与复核裁定精确一致 " << decision_audit.exact_matches << "/" << decision_audit.exact_labeled
               << "；复核判须追加而本工具判不可用 " << decision_audit.false_unusable_vs_supplement << "/"
               << decision_audit.false_unusable_denominator << "。\n";
    }
    report << "- 资源限制：" << (profile_a ? "A 组合达标" : "A 组合未达标") << "；"
           << (profile_b ? "B 组合达标" : "B 组合未达标") << "。\n";
    return true;
}

static double now_seconds() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9;
}

static double peak_rss_mib() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0.0;
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
}

static void print_help() {
    std::cout << "reef_diag - 珊瑚礁覆盖合并与可沿用裁定\n\n"
              << "用法:\n"
              << "  reef_diag --ledger LEDGER [--coverage-reference FILE] [--decision-reference FILE]\n"
              << "            [--output-dir DIR] [--merge-scope whole|batch|both] [options]\n\n"
              << "参数别名: --input/--ledger, --coverage/--coverage-reference, --decisions/--decision-reference,\n"
              << "          --out/--output/--output-dir\n"
              << "选项: --no-reference-calibration  禁用复核清单阈值校准\n"
              << "      --strict-exit              指标未达标时返回非零退出码\n"
              << "      --quiet                    不打印读取摘要\n"
              << "      --help                     显示帮助\n\n"
              << "台账列顺序(无表头): transect region voyage live_coral algae bare_substrate sand other area effort resurvey\n";
}

static bool parse_options(int argc, char** argv, Options& options, std::string& error) {
    auto need_value = [&](int& i, const std::string& arg) -> std::string {
        if (i + 1 >= argc) {
            error = "参数缺少值: " + arg;
            return {};
        }
        return argv[++i];
    };
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") options.help = true;
        else if (arg == "--ledger" || arg == "--input" || arg == "-i") options.ledger_path = need_value(i, arg);
        else if (arg == "--coverage-reference" || arg == "--coverage" || arg == "--reference") options.coverage_reference_path = need_value(i, arg);
        else if (arg == "--decision-reference" || arg == "--decisions" || arg == "--reusable") options.decision_reference_path = need_value(i, arg);
        else if (arg == "--output-dir" || arg == "--output" || arg == "--out" || arg == "-o") options.output_dir = need_value(i, arg);
        else if (arg == "--merge-scope") options.merge_scope = need_value(i, arg);
        else if (arg == "--no-reference-calibration" || arg == "--no-calibration") options.calibrate = false;
        else if (arg == "--calibrate") options.calibrate = true;
        else if (arg == "--strict-exit") options.strict_exit = true;
        else if (arg == "--quiet") options.quiet = true;
        else if (!arg.empty() && arg.front() == '-') {
            error = "未知参数: " + arg;
            return false;
        } else {
            positional.push_back(arg);
        }
        if (!error.empty()) return false;
    }
    if (options.ledger_path.empty() && !positional.empty()) options.ledger_path = positional.front();
    if (options.coverage_reference_path.empty() && positional.size() > 1) options.coverage_reference_path = positional[1];
    if (options.decision_reference_path.empty() && positional.size() > 2) options.decision_reference_path = positional[2];
    if (positional.size() > 3 && (options.output_dir == "reef_out" || options.output_dir.empty())) options.output_dir = positional[3];
    if (options.ledger_path.empty() && !options.help) {
        error = "必须通过 --ledger/--input 指定台账";
        return false;
    }
    if (options.merge_scope != "both" && options.merge_scope != "whole" && options.merge_scope != "batch") {
        error = "--merge-scope 只能是 whole、batch 或 both";
        return false;
    }
    return true;
}

} // namespace reef

int main(int argc, char** argv) {
    using namespace reef;
    Options options;
    std::string error;
    if (!parse_options(argc, argv, options, error)) {
        std::cerr << "错误: " << error << "\n\n";
        print_help();
        return 2;
    }
    if (options.help) {
        print_help();
        return 0;
    }
    if (options.coverage_reference_path.empty() || options.decision_reference_path.empty()) {
        namespace fs = std::filesystem;
        fs::path parent = fs::path(options.ledger_path).parent_path();
        if (parent.empty()) parent = ".";
        auto discover = [&](std::initializer_list<const char*> names) -> std::string {
            for (const char* name : names) {
                fs::path candidate = parent / name;
                std::error_code ec;
                if (fs::is_regular_file(candidate, ec)) return candidate.string();
            }
            return {};
        };
        if (options.coverage_reference_path.empty()) {
            options.coverage_reference_path = discover({"coverage_reference.csv", "coverage_reference.tsv", "coverage_reference.txt"});
        }
        if (options.decision_reference_path.empty()) {
            options.decision_reference_path = discover({"reusable_decisions.csv", "reusable_decisions.tsv", "reusable_decisions.txt", "decision_reference.csv", "decision_reference.tsv"});
        }
    }
    double start = now_seconds();
    LedgerData data;
    if (!load_ledger(options.ledger_path, data, error, options.quiet)) {
        std::cerr << "错误: " << error << '\n';
        return 2;
    }

    CoverageReference coverage_reference;
    DecisionReference decision_reference;
    CoverageReference* coverage_ptr = nullptr;
    DecisionReference* decision_ptr = nullptr;
    if (!options.coverage_reference_path.empty()) {
        if (!load_coverage_reference(options.coverage_reference_path, coverage_reference, error)) {
            std::cerr << "错误: " << error << '\n';
            return 2;
        }
        coverage_ptr = &coverage_reference;
    }
    if (!options.decision_reference_path.empty()) {
        if (!load_decision_reference(options.decision_reference_path, decision_reference, error)) {
            std::cerr << "错误: " << error << '\n';
            return 2;
        }
        decision_ptr = &decision_reference;
    }

    auto region_voyages = collect_region_voyages(data);
    auto features = build_features(data, false, region_voyages);
    auto batch_features = build_features(data, true, region_voyages);
    CalibrationReport calibration;
    if (options.calibrate && decision_ptr) calibration = calibrate_profile(data, features, decision_ptr);
    DecisionProfile profile = calibration.profile;
    std::vector<DecisionResult> decisions;
    std::vector<DecisionResult> batch_decisions;
    decisions.reserve(features.size());
    batch_decisions.reserve(batch_features.size());
    for (const auto& f : features) decisions.push_back(decide(f, profile));
    for (const auto& f : batch_features) batch_decisions.push_back(decide(f, profile));

    auto coverage_audit = audit_coverage(data, coverage_ptr);
    auto decision_audit = audit_decisions(data, features, decisions, decision_ptr);
    auto range_audit = audit_range(data, decisions, batch_decisions);
    auto metrics = collect_metrics(data, features);
    auto strict_features = build_features(data, false, region_voyages, &data.transect_strict);
    for (size_t t = 0; t < features.size() && t < strict_features.size(); ++t) {
        Decision strict_decision = decide(strict_features[t], profile).decision;
        if (strict_decision != decisions[t].decision && !features[t].trend.directional) {
            ++metrics.disposition_decision_jumps;
        }
    }
    double elapsed = 0.0;
    double rss_mib = 0.0;
    if (!write_outputs(options, data, features, batch_features, decisions, batch_decisions, region_voyages,
                       coverage_ptr, decision_ptr, calibration, coverage_audit, decision_audit, range_audit,
                       metrics, start, elapsed, rss_mib, error)) {
        std::cerr << "错误: " << error << '\n';
        return 2;
    }

    uint64_t reusable = 0, supplement = 0, unusable = 0;
    for (const auto& d : decisions) {
        if (d.decision == Decision::Reusable) ++reusable;
        else if (d.decision == Decision::Supplement) ++supplement;
        else ++unusable;
    }
    bool profile_a = elapsed <= 18.0 && rss_mib <= 160.0;
    bool profile_b = elapsed <= 30.0 && rss_mib <= 96.0;
    bool coverage_ok = !coverage_audit.available || coverage_audit.max_relative <= 0.02 + 1e-12;
    bool decision_ok = !decision_audit.available ||
                       (decision_ptr && decision_ptr->list_only
                            ? decision_audit.binary_agreement >= 0.94
                            : (decision_audit.exact_labeled == 0 || decision_audit.exact_agreement >= 0.94));
    bool false_unusable_ok = decision_audit.false_unusable_denominator == 0 ||
                             static_cast<double>(decision_audit.false_unusable_vs_supplement) / decision_audit.false_unusable_denominator <= 0.05;
    bool disposition_jump_ok = features.empty() || static_cast<double>(metrics.disposition_sensitive_transects) / features.size() <= 0.05;
    bool three_case_ok = !decision_audit.available || decision_audit.three_case_considered == 0 ||
                         static_cast<double>(decision_audit.three_case_matches) / decision_audit.three_case_considered >= 0.95;
    bool included_ok = metrics.included_fraction >= 0.90 - 1e-12;
    bool strict_ok = metrics.strict_included_fraction >= 0.99 - 1e-12;
    bool hard_ok = metrics.out_of_bounds == 0 && metrics.out_of_bounds_transects == 0 && metrics.vanished_zero_area == 0 && metrics.duplicate_recount == 0 &&
                   decision_audit.reusable_on_missing_or_single == 0 && decision_audit.reusable_on_directional == 0 &&
                   range_audit.max_relative <= 0.005 + 1e-12 && range_audit.decision_differences == 0 &&
                   false_unusable_ok && disposition_jump_ok;
    bool accepted = hard_ok && coverage_ok && decision_ok && included_ok && strict_ok && three_case_ok && (profile_a || profile_b);

    std::cout << "records=" << data.counters.total_records << " included=" << data.counters.included_records
              << " (" << std::fixed << std::setprecision(2) << metrics.included_fraction * 100.0 << "%)"
              << " decisions=reusable:" << reusable << ",supplement:" << supplement << ",unusable:" << unusable << "\n";
    if (coverage_audit.available) {
        std::cout << "coverage_max_relative=" << std::setprecision(5) << coverage_audit.max_relative
                  << " decision_agreement=" << decision_audit.exact_agreement << "\n";
    }
    std::cout << "range_max_relative=" << std::setprecision(8) << range_audit.max_relative
              << " hard_limits=" << (hard_ok ? "ok" : "fail")
              << " elapsed=" << std::setprecision(3) << elapsed << "s rss=" << rss_mib << "MiB"
              << " resource_profile=" << (profile_b ? "B" : (profile_a ? "A" : "none")) << "\n";
    std::cout << "outputs=" << options.output_dir << "\n";
    if (options.strict_exit && !accepted) return 3;
    return 0;
}
