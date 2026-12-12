#include "kb/generator.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <sstream>

#include "kb/engine.hpp"

namespace kb {

namespace {

class Rng {
public:
    explicit Rng(uint64_t seed) : state_(seed) {}
    uint64_t nextU64() {
        uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    double uniform01() {
        return static_cast<double>(nextU64() >> 11) * 0x1.0p-53;
    }
    double uniform(double lo, double hi) {
        return lo + (hi - lo) * uniform01();
    }
    int uniformInt(int lo, int hi) {  // 闭区间
        return lo + static_cast<int>(nextU64() %
                                     static_cast<uint64_t>(hi - lo + 1));
    }
    double normal(double mean, double sd) {
        if (haveSpare_) {
            haveSpare_ = false;
            return mean + sd * spare_;
        }
        double u1 = 0.0;
        while (u1 <= 1e-12) u1 = uniform01();
        double u2 = uniform01();
        double mag = std::sqrt(-2.0 * std::log(u1));
        spare_ = mag * std::sin(2.0 * M_PI * u2);
        haveSpare_ = true;
        return mean + sd * mag * std::cos(2.0 * M_PI * u2);
    }

private:
    uint64_t state_;
    double spare_ = 0.0;
    bool haveSpare_ = false;
};

std::string zeroPad(long v, int width) {
    std::ostringstream os;
    os << std::setw(width) << std::setfill('0') << v;
    return os.str();
}

}  // namespace

GeneratedData generateSeason(const GenConfig& cfg) {
    Rng rng(cfg.seed);
    GeneratedData out;

    // 1) 在产名册（全集）；若指定组合数与 stations*grades 不一致，自动排布
    int stations = cfg.stations;
    int grades = cfg.grades;
    if (cfg.comboCount > 0 && cfg.comboCount != stations * grades) {
        grades = std::max(2, static_cast<int>(std::sqrt(cfg.comboCount)));
        while (grades > 2 && stations * grades > cfg.comboCount) --grades;
        stations = (cfg.comboCount + grades - 1) / grades;
        while (stations * grades > cfg.comboCount) --stations;
    }
    for (int s = 1; s <= stations; ++s)
        for (int g = 1; g <= grades; ++g)
            out.roster.emplace_back("W" + zeroPad(s, 3),
                                    "G" + zeroPad(g, 2));
    const int total = static_cast<int>(out.roster.size());

    std::vector<int> order(total);
    std::iota(order.begin(), order.end(), 0);
    for (int i = total - 1; i > 0; --i) {
        int j = rng.uniformInt(0, i);
        std::swap(order[i], order[j]);
    }

    enum class Cat { Citable, Single, Zero, NoSample };
    std::vector<Cat> cat(total, Cat::Citable);
    int noSampleCount = static_cast<int>(std::lround(total * cfg.noSampleFraction));
    int specialCount = static_cast<int>(std::lround(total * cfg.specialFraction));
    int ptr = 0;
    for (int k = 0; k < noSampleCount; ++k) cat[order[ptr++]] = Cat::NoSample;
    int singleCount = specialCount / 2;
    int zeroCount = specialCount - singleCount;
    for (int k = 0; k < singleCount; ++k) cat[order[ptr++]] = Cat::Single;
    for (int k = 0; k < zeroCount; ++k) cat[order[ptr++]] = Cat::Zero;

    // 2) 各组合均值与组内噪声：牌号拉开均值，工位加小抖动，保证相邻可区分
    std::vector<double> meanOf(total);
    std::vector<double> sdOf(total);
    for (int i = 0; i < total; ++i) {
        int gradeIdx = i % grades;
        meanOf[i] = 220.0 + gradeIdx * 170.0 + rng.normal(0.0, 18.0);
        sdOf[i] = rng.uniform(9.0, 22.0);
    }

    // 3) 样本量分配，使去重匣钵总数 ≈ targetRecords/(1+recheckRate)
    int targetUnique = static_cast<int>(
        std::lround(cfg.targetRecords / (1.0 + cfg.recheckRate)));
    std::vector<int> nOf(total, 0);
    int citableCount = 0;
    for (int i = 0; i < total; ++i) {
        if (cat[i] == Cat::NoSample) nOf[i] = 0;
        else if (cat[i] == Cat::Single) nOf[i] = 1;
        else if (cat[i] == Cat::Zero) nOf[i] = rng.uniformInt(6, 10);
        else ++citableCount;
    }
    int floorN = std::max(cfg.minCitableN, cfg.minNForSubsample);
    std::vector<int> citableIdx;
    for (int i = 0; i < total; ++i)
        if (cat[i] == Cat::Citable) citableIdx.push_back(i);

    int fixedN = 0;
    for (int i = 0; i < total; ++i)
        if (cat[i] != Cat::Citable) fixedN += nOf[i];
    // 目标去重数是硬约束；可引用组合下限按可行预算自适应
    int budget = std::max(citableCount, targetUnique - fixedN);
    int floor = floorN;
    if (citableCount > 0)
        floor = std::clamp(budget / citableCount, 2, floorN);

    // 对数均匀权重制造规模差异，另设两个大组合（保证百倍差距可控）
    std::vector<double> weights(citableCount);
    for (size_t k = 0; k < citableIdx.size(); ++k)
        weights[k] = std::exp(rng.uniform(0.0, 1.0));
    if (citableCount >= 2) {
        weights[0] = std::exp(3.2);
        weights[1] = std::exp(2.8);
    }
    double wsum = std::accumulate(weights.begin(), weights.end(), 0.0);
    int allocated = 0;
    for (size_t k = 0; k < citableIdx.size(); ++k) {
        int n = static_cast<int>(std::lround(budget * weights[k] / wsum));
        n = std::max(n, floor);
        nOf[citableIdx[k]] = n;
        allocated += n;
    }
    // 有界逐项配平到目标去重数（硬约束）
    int diff = targetUnique - (allocated + fixedN);
    size_t cursor = 0;
    int balanceGuard = 0;
    while (diff != 0 && citableCount > 0 &&
           balanceGuard++ < 4 * targetUnique + 100) {
        int idx = citableIdx[cursor % citableIdx.size()];
        if (diff > 0) {
            ++nOf[idx];
            --diff;
        } else if (nOf[idx] > floor) {
            --nOf[idx];
            ++diff;
        }
        ++cursor;
        if (cursor % static_cast<size_t>(citableCount) == 0) {
            bool anyAboveFloor = false;
            for (int ci : citableIdx)
                if (nOf[ci] > floor) { anyAboveFloor = true; break; }
            if (!anyAboveFloor) break;  // 已达可行下界，保持现状
        }
    }


    // 4) 生成去重匣钵及其主记录
    struct SaggarInfo {
        std::string id;
        std::string station;
        std::string grade;
        double loadKg;
        std::string batch;
        double valueKAm;
        Unit primaryUnit;
    };
    std::vector<SaggarInfo> saggars;
    saggars.reserve(targetUnique);
    long seq = 0;
    for (int i = 0; i < total; ++i) {
        const auto& [station, grade] = out.roster[i];
        double fixedValue = meanOf[i];
        for (int k = 0; k < nOf[i]; ++k) {
            SaggarInfo si;
            si.id = "S" + zeroPad(++seq, 6);
            si.station = station;
            si.grade = grade;
            si.loadKg = rng.uniform(8.0, 46.0);
            si.batch = "B" + zeroPad(rng.uniformInt(1, 13), 2);
            if (cat[i] == Cat::Zero)
                si.valueKAm = fixedValue;  // 读数完全一致
            else
                si.valueKAm = meanOf[i] + rng.normal(0.0, sdOf[i]);
            si.primaryUnit = rng.uniform01() < cfg.oeRate ? Unit::Oe
                                                           : Unit::KAm;
            saggars.push_back(std::move(si));
        }
    }

    auto toRow = [&](const SaggarInfo& si, Unit unit,
                     const std::string& batch) {
        SaggarRecord r;
        r.station = si.station;
        r.grade = si.grade;
        r.loadKg = si.loadKg;
        r.batch = batch;
        r.saggarId = si.id;
        r.unit = unit;
        r.hcRaw = unit == Unit::Oe ? si.valueKAm * kOePerKAm : si.valueKAm;
        return r;
    };

    for (const auto& si : saggars)
        out.records.push_back(toRow(si, si.primaryUnit, si.batch));

    // 5) 复检行：同一只匣钵在新批次再次出现（单位可能切换），去重时不得串组
    int rechecks = static_cast<int>(
        std::lround(saggars.size() * cfg.recheckRate));
    for (int k = 0; k < rechecks; ++k) {
        const SaggarInfo& si = saggars[rng.uniformInt(
            0, static_cast<int>(saggars.size()) - 1)];
        Unit unit = rng.uniform01() < 0.5
                        ? (si.primaryUnit == Unit::Oe ? Unit::KAm : Unit::Oe)
                        : si.primaryUnit;
        std::string batch = "R" + zeroPad(rng.uniformInt(1, 9), 2);
        out.records.push_back(toRow(si, unit, batch));
    }

    for (int i = static_cast<int>(out.records.size()) - 1; i > 0; --i) {
        int j = rng.uniformInt(0, i);
        std::swap(out.records[i], out.records[j]);
    }

    // 6) 核定清单：在同一份去重数据上独立跑一遍估计规则作为评审基准
    ReviewInputs ri;
    ri.records = out.records;
    ri.roster = out.roster;
    ReviewReport ref = runReview(ri);
    out.lab.global.n = ref.global.n;
    out.lab.global.center = ref.global.center;
    out.lab.global.width = ref.global.relWidth;
    out.lab.global.weight = 1.0;
    for (const auto& c : ref.combos) {
        LabEntry e;
        e.station = c.station;
        e.grade = c.grade;
        e.status = c.status;
        e.n = c.n;
        e.center = c.citable() ? c.center
                               : std::numeric_limits<double>::quiet_NaN();
        e.width = c.relWidth;
        e.weight = c.weight;
        out.lab.combos.push_back(std::move(e));
    }
    for (const auto& p : ref.pairs)
        out.lab.pairVerdicts.emplace(
            makePairKey(p.station1, p.grade1, p.station2, p.grade2),
            p.distinguishable);
    return out;
}

void writeRecords(const std::string& path,
                  const std::vector<SaggarRecord>& records) {
    std::ofstream out(path);
    out << "# kb saggar records v1\n";
    out << "station|grade|load_kg|batch|saggar_id|hc|unit\n";
    out << std::setprecision(17);
    for (const auto& r : records) {
        out << r.station << "|" << r.grade << "|" << r.loadKg << "|"
            << r.batch << "|" << r.saggarId << "|" << r.hcRaw << "|"
            << (r.unit == Unit::Oe ? "Oe" : "kA/m") << "\n";
    }
}

void writeRoster(const std::string& path,
                 const std::vector<std::pair<std::string, std::string>>& r) {
    std::ofstream out(path);
    out << "# kb in-production roster v1\nstation|grade\n";
    for (const auto& [s, g] : r) out << s << "|" << g << "\n";
}

void writeLabFile(const std::string& path, const LabFile& lab) {
    std::ofstream out(path);
    out << std::setprecision(17);
    out << "# kb lab reference v1\nSECTION=GLOBAL\n";
    out << "n=" << lab.global.n << "\n";
    out << "center=" << lab.global.center << "\n";
    out << "width=" << lab.global.width << "\n";
    out << "weight=" << lab.global.weight << "\n";
    out << "SECTION=COMBO\n";
    out << "station|grade|status|n|center|width|weight\n";
    for (const auto& e : lab.combos) {
        out << e.station << "|" << e.grade << "|" << statusName(e.status)
            << "|" << e.n << "|";
        if (e.status == ComboStatus::Citable)
            out << e.center << "|" << e.width << "|";
        else
            out << "NA|NA|";
        out << e.weight << "\n";
    }
    out << "SECTION=PAIR\npair|distinguishable\n";
    for (const auto& [key, verdict] : lab.pairVerdicts)
        out << key << "|" << (verdict ? 1 : 0) << "\n";
}

}  // namespace kb
