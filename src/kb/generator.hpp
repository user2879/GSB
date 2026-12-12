#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "kb/parse.hpp"

namespace kb {

struct GenConfig {
    int targetRecords = 5000;   // 原始匣钵记录条数（含复检重复行）
    int comboCount = 0;         // >0 时自动排布；0 表示直接用 stations*grades
    int stations = 35;          // 窑车工位数
    int grades = 10;            // 装料牌号数
    double specialFraction = 0.15;  // 单匣钵 + 读数全同组合占在产组合比例
    double noSampleFraction = 0.03; // 整轮缺样组合比例（计入在产名册、不计入 15%）
    int minCitableN = 12;       // 可引用组合最小有效匣钵数
    double recheckRate = 0.08;  // 复检导致的重复行比例
    double oeRate = 0.5;        // 以奥斯特登记的行比例
    uint64_t seed = 20261212;
    // 缩放不变量测试用：保证最小可引用组合缩放 0.2 后仍有 >=2 个样点
    int minNForSubsample = 0;
};

struct GeneratedData {
    std::vector<SaggarRecord> records;
    std::vector<std::pair<std::string, std::string>> roster;
    LabFile lab;  // 用同一套估计规则在去重数据上独立核定的清单
};

GeneratedData generateSeason(const GenConfig& cfg);

void writeRecords(const std::string& path, const std::vector<SaggarRecord>& records);
void writeRoster(const std::string& path,
                 const std::vector<std::pair<std::string, std::string>>& roster);
void writeLabFile(const std::string& path, const LabFile& lab);

}  // namespace kb
