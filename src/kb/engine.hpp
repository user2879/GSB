#pragma once

#include <map>
#include <string>
#include <vector>

#include "kb/parse.hpp"
#include "kb/stats.hpp"

namespace kb {

struct ComboResult {
    std::string station;
    std::string grade;
    ComboStatus status = ComboStatus::NoSample;
    int n = 0;                    // 参与估计的有效（去重后）匣钵数
    double center = 0.0;          // kA/m，不可引用时为 NaN
    double halfWidth = 0.0;      // 90% 区间半宽，不可引用时为 0
    double relWidth = 0.0;        // 端点相对宽度 = 2*halfWidth
    double totalLoad = 0.0;       // 有效匣钵装料量合计（kg）
    double weight = 0.0;          // 权重占比 = n / 全区有效匣钵总数
    bool widthCapOk = true;       // 小占比组合宽度是否不超过全区宽度的 3 倍

    bool citable() const { return status == ComboStatus::Citable; }
};

struct GlobalResult {
    int n = 0;
    double center = 0.0;
    double halfWidth = 0.0;
    double relWidth = 0.0;
    double totalLoad = 0.0;
};

struct PairVerdict {
    std::string station1;
    std::string grade1;
    std::string station2;
    std::string grade2;
    bool distinguishable = false;
};

struct ReviewReport {
    std::vector<ComboResult> combos;   // 按 station,grade 排序
    GlobalResult global;
    std::vector<PairVerdict> pairs;    // 相邻组合对，按排序顺序
    int totalCombos() const;
    int citableCombos() const;
    int nonCitableCombos() const;
};

struct ReviewInputs {
    std::vector<SaggarRecord> records;
    // 本季在产名册；为空时仅以记录中出现过的组合为全集
    std::vector<std::pair<std::string, std::string>> roster;
};

// 复核内核：去重、归组、专门状态裁决、逐组合与全区估计、相邻差异裁决、宽度上限审计。
ReviewReport runReview(const ReviewInputs& inputs);

// 与核定清单比对的容差结果
struct ToleranceCheck {
    int centerMismatchCombo = 0;   // 中心估计偏差超 2% 的组合数
    int centerMismatchGlobal = 0;
    int countMismatch = 0;         // 有效匣钵数与核定值不一致的组合数
    int statusMismatch = 0;        // 专门状态与核定清单不一致的组合数
    int pairMismatch = 0;          // 相邻差异结论不一致的组合对数
    int widthCapViolation = 0;     // 小占比组合宽度超过全区 3 倍的组合数
    bool allOk() const;
};

ToleranceCheck checkAgainstLab(const ReviewReport& report, const LabFile& lab,
                               double centerTol = 0.02);

}  // namespace kb
