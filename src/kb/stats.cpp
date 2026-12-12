#include "kb/stats.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <unordered_map>

namespace kb {

const char* statusName(ComboStatus s) {
    switch (s) {
        case ComboStatus::Citable: return "CITABLE";
        case ComboStatus::SingleSaggar: return "SINGLE_SAGGAR";
        case ComboStatus::ZeroSpread: return "ZERO_SPREAD";
        case ComboStatus::NoSample: return "NO_SAMPLE";
    }
    return "UNKNOWN";
}

const char* statusReason(ComboStatus s) {
    switch (s) {
        case ComboStatus::Citable: return "OK";
        case ComboStatus::SingleSaggar:
            return "ONLY_ONE_EFFECTIVE_SAGGAR";
        case ComboStatus::ZeroSpread:
            return "ALL_COERCIVITY_READINGS_IDENTICAL";
        case ComboStatus::NoSample:
            return "NO_SAGGER_SAMPLED_DURING_WHOLE_CAMPAIGN";
    }
    return "UNKNOWN";
}

bool parseStatus(const std::string& name, ComboStatus& out) {
    if (name == "CITABLE") { out = ComboStatus::Citable; return true; }
    if (name == "SINGLE_SAGGAR") { out = ComboStatus::SingleSaggar; return true; }
    if (name == "ZERO_SPREAD") { out = ComboStatus::ZeroSpread; return true; }
    if (name == "NO_SAMPLE") { out = ComboStatus::NoSample; return true; }
    return false;
}

double toKAm(double value, Unit unit) {
    return unit == Unit::Oe ? value / kOePerKAm : value;
}

namespace {

// 对数伽马函数（Lanczos）
double gammln(double xx) {
    static const double cof[6] = {
        76.18009172947146, -86.50532032941677, 24.01409824083091,
        -1.231739572450155, 0.1208650973866179e-2, -0.5395239384953e-5};
    double x = xx;
    double y = xx;
    double tmp = x + 5.5;
    tmp -= (x + 0.5) * std::log(tmp);
    double ser = 1.000000000190015;
    for (double c : cof) {
        ++y;
        ser += c / y;
    }
    return -tmp + std::log(2.5066282746310005 * ser / x);
}

// 不完全贝塔函数的连分式
double betacf(double a, double b, double x) {
    const int maxIter = 200;
    const double eps = 3.0e-14;
    const double fpmin = 1.0e-300;
    double qab = a + b;
    double qap = a + 1.0;
    double qam = a - 1.0;
    double c = 1.0;
    double d = 1.0 - qab * x / qap;
    if (std::fabs(d) < fpmin) d = fpmin;
    d = 1.0 / d;
    double h = d;
    for (int m = 1; m <= maxIter; ++m) {
        int m2 = 2 * m;
        double aa = m * (b - m) * x / ((qam + m2) * (a + m2));
        d = 1.0 + aa * d;
        if (std::fabs(d) < fpmin) d = fpmin;
        c = 1.0 + aa / c;
        if (std::fabs(c) < fpmin) c = fpmin;
        d = 1.0 / d;
        h *= d * c;
        aa = -(a + m) * (qab + m) * x / ((a + m2) * (qap + m2));
        d = 1.0 + aa * d;
        if (std::fabs(d) < fpmin) d = fpmin;
        c = 1.0 + aa / c;
        if (std::fabs(c) < fpmin) c = fpmin;
        d = 1.0 / d;
        double del = d * c;
        h *= del;
        if (std::fabs(del - 1.0) < eps) break;
    }
    return h;
}

// 正则化不完全贝塔函数 I_x(a,b)
double betai(double x, double a, double b) {
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    double bt = std::exp(gammln(a + b) - gammln(a) - gammln(b) +
                         a * std::log(x) + b * std::log(1.0 - x));
    if (x < (a + 1.0) / (a + b + 2.0))
        return bt * betacf(a, b, x) / a;
    return 1.0 - bt * betacf(b, a, 1.0 - x) / b;
}

double invBetai(double p, double a, double b) {
    if (p <= 0.0) return 0.0;
    if (p >= 1.0) return 1.0;
    double lo = 0.0;
    double hi = 1.0;
    double x = 0.5;
    for (int i = 0; i < 100; ++i) {
        x = (lo + hi) * 0.5;
        double f = betai(x, a, b);
        if (f < p) lo = x; else hi = x;
        if (hi - lo < 1.0e-15) break;
    }
    return x;
}

// 学生 t 分布 CDF
double tCdf(double t, double df) {
    double x = df / (df + t * t);
    double ib = betai(x, df * 0.5, 0.5);
    return t >= 0.0 ? 1.0 - 0.5 * ib : 0.5 * ib;
}

}  // namespace

double invBetaRegularized(double p, double a, double b) {
    return invBetai(p, a, b);
}

double tQuantile90(int df) {
    static std::unordered_map<int, double> cache;
    if (df < 1) return std::numeric_limits<double>::quiet_NaN();
    if (auto it = cache.find(df); it != cache.end()) return it->second;
    double q;
    if (df >= 2000) {
        q = normalQuantile(0.95);
    } else {
        double lo = 0.0;
        double hi = 200.0;
        double t = 6.0;
        for (int i = 0; i < 100; ++i) {
            t = (lo + hi) * 0.5;
            double f = tCdf(t, static_cast<double>(df));
            if (f < 0.95) lo = t; else hi = t;
            if (hi - lo < 1.0e-12) break;
        }
        q = t;
    }
    cache[df] = q;
    return q;
}

// Peter Acklam 标准正态逆 CDF
double normalQuantile(double p) {
    static const double a[6] = {
        -3.969683028665376e+01, 2.209460984245205e+02, -2.759285104469687e+02,
        1.383577518672690e+02, -3.066479806614716e+01, 2.506628277459239e+00};
    static const double b[5] = {
        -5.447609879822406e+01, 1.615858368580409e+02, -1.556989798598866e+02,
        6.680131188771972e+01, -1.328068155288572e+01};
    static const double c[6] = {
        -7.784894002430293e-03, -3.223964580411365e-01, -2.400758277161838e+00,
        -2.549732539343734e+00, 4.374664141464968e+00, 2.938163982698783e+00};
    static const double d[4] = {
        7.784695709041462e-03, 3.224671290700398e-01, 2.445134137142996e+00,
        3.754408661907416e+00};
    const double plow = 0.02425;
    const double phigh = 1.0 - plow;
    if (p < plow) {
        double q = std::sqrt(-2.0 * std::log(p));
        return (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
               ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
    }
    if (p <= phigh) {
        double q = p - 0.5;
        double r = q * q;
        return ((((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q) /
               (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
    }
    double q = std::sqrt(-2.0 * std::log(1.0 - p));
    return -(((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
           ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
}

ComboEstimate estimate90(const std::vector<double>& valuesKAm) {
    ComboEstimate est;
    est.n = static_cast<int>(valuesKAm.size());
    if (est.n == 0) return est;
    double sum = 0.0;
    for (double v : valuesKAm) sum += v;
    est.mean = sum / est.n;
    if (est.n < 2) return est;
    double ss = 0.0;
    for (double v : valuesKAm) {
        double d = v - est.mean;
        ss += d * d;
    }
    double variance = ss / (est.n - 1);
    // 数值阈值：相对离散度低于 1e-12 视为读数完全一致，避免浮点残差误判可引用
    double scale = std::fabs(est.mean) > 1e-12 ? std::fabs(est.mean) : 1.0;
    if (variance <= 0.0 || variance / (scale * scale) < 1e-24)
        return est;  // 读数完全一致，halfWidth 保持 0
    est.sampleSd = std::sqrt(variance);
    est.halfWidth = tQuantile90(est.n - 1) * est.sampleSd /
                    std::sqrt(static_cast<double>(est.n));
    return est;
}

}  // namespace kb
