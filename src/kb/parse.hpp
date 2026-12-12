#pragma once

#include <map>
#include <string>
#include <vector>

#include "kb/stats.hpp"

namespace kb {

struct SaggarRecord {
    std::string station;      // 窑车工位
    std::string grade;        // 装料牌号
    double loadKg = 0.0;      // 装料量
    std::string batch;        // 装料批次号
    std::string saggarId;     // 匣钵唯一编号（复检跨批次复用同一编号）
    double hcRaw = 0.0;       // 矫顽力登记读数（原始单位）
    Unit unit = Unit::KAm;
    long lineNo = 0;
};

struct LabEntry {
    std::string station;
    std::string grade;
    ComboStatus status = ComboStatus::NoSample;
    int n = 0;
    double center = 0.0;          // 核定中心估计（kA/m），不可引用时为 NaN
    double width = 0.0;           // 核定可引用区间端点相对宽度（kA/m），不可引用时为 0
    double weight = 0.0;          // 核定权重占比
};

struct LabGlobal {
    int n = 0;
    double center = 0.0;
    double width = 0.0;
    double weight = 0.0;
};

struct LabFile {
    std::vector<LabEntry> combos;                 // 已按 station,grade 排序
    LabGlobal global;
    std::map<std::string, bool> pairVerdicts;    // "s1|g1<->s2|g2" -> 可区分
};

// 解析整季匣钵记录（# 开头为注释，含表头）
std::vector<SaggarRecord> parseRecords(const std::string& path);

// 解析实验室独立核定清单
LabFile parseLabFile(const std::string& path);

// 解析本季在产窑车工位×牌号名册（每行：station<TAB>grade）
std::vector<std::pair<std::string, std::string>> parseRoster(const std::string& path);

std::string makeComboKey(const std::string& station, const std::string& grade);
std::string makePairKey(const std::string& station1, const std::string& grade1,
                        const std::string& station2, const std::string& grade2);

}  // namespace kb
