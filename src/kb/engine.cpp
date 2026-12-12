#include "kb/engine.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace kb {

namespace {

struct GroupData {
    std::string station;
    std::string grade;
    std::vector<double> values;   // 归一化到 kA/m 的去重读数
    double totalLoad = 0.0;
};

}  // namespace

int ReviewReport::totalCombos() const {
    return static_cast<int>(combos.size());
}

int ReviewReport::citableCombos() const {
    int k = 0;
    for (const auto& c : combos)
        if (c.citable()) ++k;
    return k;
}

int ReviewReport::nonCitableCombos() const {
    return totalCombos() - citableCombos();
}

bool ToleranceCheck::allOk() const {
    return centerMismatchCombo == 0 && centerMismatchGlobal == 0 &&
           countMismatch == 0 && statusMismatch == 0 && pairMismatch == 0 &&
           widthCapViolation == 0;
}

ReviewReport runReview(const ReviewInputs& inputs) {
    // 1) 组合全集：在产名册 ∪ 记录中实际出现的组合
    std::map<std::string, std::pair<std::string, std::string>> comboSet;
    auto registerCombo = [&](const std::string& station,
                             const std::string& grade) {
        comboSet.emplace(makeComboKey(station, grade),
                         std::make_pair(station, grade));
    };
    for (const auto& [station, grade] : inputs.roster)
        registerCombo(station, grade);
    for (const auto& r : inputs.records)
        registerCombo(r.station, r.grade);

    std::unordered_map<std::string, GroupData> groups;
    groups.reserve(comboSet.size() * 2);

    // 2) 同一只匣钵（复检跨批次）只计一次，读数固定落在其登记组合
    std::unordered_set<std::string> seenSaggars;
    seenSaggars.reserve(inputs.records.size() * 2);

    int droppedMisassigned = 0;
    for (const auto& r : inputs.records) {
        std::string key = makeComboKey(r.station, r.grade);
        auto it = groups.find(key);
        if (it == groups.end()) {
            GroupData g;
            g.station = r.station;
            g.grade = r.grade;
            it = groups.emplace(key, std::move(g)).first;
        }
        if (!seenSaggars.insert(r.saggarId).second) {
            // 复检行：同一匣钵已在其所属组合计过，直接丢弃且不跨组迁移
            continue;
        }
        it->second.values.push_back(toKAm(r.hcRaw, r.unit));
        it->second.totalLoad += r.loadKg;
    }
    (void)droppedMisassigned;

    // 3) 逐组合状态裁决与 90% 区间估计
    ReviewReport report;
    report.combos.reserve(comboSet.size());
    int globalN = 0;
    double globalSum = 0.0;
    double globalSq = 0.0;
    double globalLoad = 0.0;

    for (const auto& [key, sg] : comboSet) {
        (void)key;
        auto git = groups.find(makeComboKey(sg.first, sg.second));
        ComboResult cr;
        cr.station = sg.first;
        cr.grade = sg.second;
        if (git == groups.end() || git->second.values.empty()) {
            cr.status = ComboStatus::NoSample;
            cr.center = std::numeric_limits<double>::quiet_NaN();
        } else {
            const auto& vals = git->second.values;
            cr.totalLoad = git->second.totalLoad;
            cr.n = static_cast<int>(vals.size());
            ComboEstimate est = estimate90(vals);
            if (cr.n == 1) {
                cr.status = ComboStatus::SingleSaggar;
                cr.center = std::numeric_limits<double>::quiet_NaN();
            } else if (est.halfWidth == 0.0) {
                cr.status = ComboStatus::ZeroSpread;
                cr.center = std::numeric_limits<double>::quiet_NaN();
            } else {
                cr.status = ComboStatus::Citable;
                cr.center = est.mean;
                cr.halfWidth = est.halfWidth;
                cr.relWidth = 2.0 * est.halfWidth;
            }
            // 全区池：所有有效（去重）匣钵都参与，不丢记录
            for (double v : vals) {
                ++globalN;
                globalSum += v;
                globalSq += v * v;
            }
            globalLoad += cr.totalLoad;
        }
        report.combos.push_back(std::move(cr));
    }

    // 4) 全区中心估计与名义 90% 区间（全区有效匣钵池）
    report.global.n = globalN;
    report.global.totalLoad = globalLoad;
    if (globalN > 0) {
        report.global.center = globalSum / globalN;
        if (globalN >= 2) {
            double var = (globalSq - globalSum * globalSum / globalN) /
                         (globalN - 1);
            double gscale =
                std::fabs(report.global.center) > 1e-12
                    ? std::fabs(report.global.center)
                    : 1.0;
            if (var > 0.0 && var / (gscale * gscale) >= 1e-24) {
                double sd = std::sqrt(var);
                report.global.halfWidth =
                    tQuantile90(globalN - 1) * sd /
                    std::sqrt(static_cast<double>(globalN));
                report.global.relWidth = 2.0 * report.global.halfWidth;
            }
        }
    }

    // 5) 权重占比（按有效匣钵数）
    for (auto& c : report.combos)
        c.weight = globalN > 0 ? static_cast<double>(c.n) / globalN : 0.0;

    // 6) 相邻组合（名册排序后）差异裁决：双方均可引用且 90% 区间不相交才可区分
    for (size_t i = 1; i < report.combos.size(); ++i) {
        const ComboResult& a = report.combos[i - 1];
        const ComboResult& b = report.combos[i];
        PairVerdict pv;
        pv.station1 = a.station;
        pv.grade1 = a.grade;
        pv.station2 = b.station;
        pv.grade2 = b.grade;
        if (a.citable() && b.citable()) {
            double alo = a.center - a.halfWidth;
            double ahi = a.center + a.halfWidth;
            double blo = b.center - b.halfWidth;
            double bhi = b.center + b.halfWidth;
            pv.distinguishable = (ahi < blo) || (bhi < alo);
        } else {
            pv.distinguishable = false;
        }
        report.pairs.push_back(std::move(pv));
    }

    // 7) 小占比组合宽度上限审计：n/全区 < 0.5% 的可引用组合，
    //    宽度不得超过全区宽度 3 倍（专门状态组合本就不给出区间）
    for (auto& c : report.combos) {
        if (!c.citable()) continue;
        double share = report.global.n > 0
                           ? static_cast<double>(c.n) / report.global.n
                           : 0.0;
        if (share < 0.005 && report.global.relWidth > 0.0)
            c.widthCapOk = c.relWidth <= 3.0 * report.global.relWidth;
    }
    return report;
}

ToleranceCheck checkAgainstLab(const ReviewReport& report, const LabFile& lab,
                               double centerTol) {
    ToleranceCheck tc;
    std::unordered_map<std::string, const ComboResult*> byKey;
    byKey.reserve(report.combos.size() * 2);
    for (const auto& c : report.combos)
        byKey.emplace(makeComboKey(c.station, c.grade), &c);

    for (const auto& e : lab.combos) {
        auto it = byKey.find(makeComboKey(e.station, e.grade));
        if (it == byKey.end()) {
            ++tc.countMismatch;
            ++tc.statusMismatch;
            continue;
        }
        const ComboResult& c = *it->second;
        if (c.status != e.status) ++tc.statusMismatch;
        if (c.n != e.n) ++tc.countMismatch;
        if (e.status == ComboStatus::Citable) {
            double denom = std::fabs(e.center) > 1e-12 ? std::fabs(e.center) : 1.0;
            if (std::fabs(c.center - e.center) / denom > centerTol)
                ++tc.centerMismatchCombo;
        }
        if (c.citable() && c.weight < 0.005 && report.global.relWidth > 0.0 &&
            c.relWidth > 3.0 * report.global.relWidth)
            ++tc.widthCapViolation;
    }
    if (report.combos.size() != lab.combos.size()) ++tc.statusMismatch;

    double gdenom = std::fabs(lab.global.center) > 1e-12
                        ? std::fabs(lab.global.center)
                        : 1.0;
    if (std::fabs(report.global.center - lab.global.center) / gdenom >
        centerTol)
        ++tc.centerMismatchGlobal;
    if (report.global.n != lab.global.n) ++tc.countMismatch;

    for (const auto& p : report.pairs) {
        std::string pk = makePairKey(p.station1, p.grade1, p.station2, p.grade2);
        auto it = lab.pairVerdicts.find(pk);
        if (it != lab.pairVerdicts.end() && it->second != p.distinguishable)
            ++tc.pairMismatch;
    }
    return tc;
}

}  // namespace kb
