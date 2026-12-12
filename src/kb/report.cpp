#include "kb/report.hpp"

#include <fstream>
#include <iomanip>
#include <sstream>

namespace kb {

std::string renderReport(const ReviewReport& report) {
    std::ostringstream os;
    os << std::setprecision(17);
    os << "# kb_review result v1 (all magnetic values in kA/m)\n";
    os << "SECTION=GLOBAL\n";
    os << "n=" << report.global.n << "\n";
    os << "center=" << report.global.center << "\n";
    os << "half_width=" << report.global.halfWidth << "\n";
    os << "width=" << report.global.relWidth << "\n";
    os << "total_load_kg=" << report.global.totalLoad << "\n";
    os << "combos=" << report.totalCombos() << "\n";
    os << "citable=" << report.citableCombos() << "\n";
    os << "non_citable=" << report.nonCitableCombos() << "\n";
    os << "SECTION=COMBO\n";
    os << "station|grade|status|reason|n|center|half_width|width|weight|total_load_kg|width_cap_ok\n";
    for (const auto& c : report.combos) {
        os << c.station << "|" << c.grade << "|" << statusName(c.status) << "|"
           << statusReason(c.status) << "|" << c.n << "|";
        if (c.citable())
            os << c.center << "|" << c.halfWidth << "|" << c.relWidth << "|";
        else
            os << "NA|NA|NA|";
        os << c.weight << "|" << c.totalLoad << "|"
           << (c.widthCapOk ? 1 : 0) << "\n";
    }
    os << "SECTION=PAIR\n";
    os << "pair|distinguishable\n";
    for (const auto& p : report.pairs) {
        os << makePairKey(p.station1, p.grade1, p.station2, p.grade2) << "|"
           << (p.distinguishable ? 1 : 0) << "\n";
    }
    // 需补样组合清单：条目数必须等于不可引用组合数
    os << "SECTION=RESAMPLE\n";
    os << "station|grade|n|weight|status|reason\n";
    for (const auto& c : report.combos) {
        if (c.citable()) continue;
        os << c.station << "|" << c.grade << "|" << c.n << "|" << c.weight
           << "|" << statusName(c.status) << "|" << statusReason(c.status)
           << "\n";
    }
    // 权重结构摘要
    os << "SECTION=WEIGHT_SUMMARY\n";
    os << "global_n|citable_n|non_citable_n|citable_weight_sum\n";
    double cw = 0.0;
    for (const auto& c : report.combos)
        if (c.citable()) cw += c.weight;
    os << report.global.n << "|" << report.citableCombos() << "|"
       << report.nonCitableCombos() << "|" << cw << "\n";
    return os.str();
}

void writeReport(const std::string& path, const ReviewReport& report) {
    std::ofstream out(path);
    if (!out) throw std::runtime_error("cannot write report: " + path);
    out << renderReport(report);
}

}  // namespace kb
