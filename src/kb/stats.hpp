#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace kb {

// 矫顽力登记单位
enum class Unit { KAm, Oe };

// 窑车工位×装料牌号组合的专门状态与原因类别
enum class ComboStatus {
    Citable,        // 样点充足且读数有离散度，可引用
    SingleSaggar,   // 仅 1 只有效匣钵
    ZeroSpread,     // 读数完全一致，无法估计离散度
    NoSample        // 整轮没有送样
};

const char* statusName(ComboStatus s);
const char* statusReason(ComboStatus s);
bool parseStatus(const std::string& name, ComboStatus& out);

// 1 kA/m 对应的奥斯特数（H(A/m) = 1000 * H(kA/m); 1 Oe = 1000/(4*pi) A/m）
constexpr double kOePerKAm = 4.0 * 3.14159265358979323846 / 10.0; // 1.256637...

double toKAm(double value, Unit unit);

// 逆正则化不完全贝塔函数 I_x^{-1}(a,b)
double invBetaRegularized(double p, double a, double b);

// 学生 t 分布双侧 90% 临界值 t_{0.95}(df)
double tQuantile90(int df);

// 标准正态分位数（均值 0、方差 1），p 取 (0,1)
double normalQuantile(double p);

struct ComboEstimate {
    int n = 0;
    double mean = 0.0;
    double sampleSd = 0.0;
    double halfWidth = 0.0;
};

// 对已归一化到 kA/m 的读数计算样本均值、样本标准差与名义 90% t 区间半宽。
// n<=1 或方差为 0 时 halfWidth 记 0，交由调用方按专门状态处理。
ComboEstimate estimate90(const std::vector<double>& valuesKAm);

}  // namespace kb
