#include "cosmic/cosmic.hpp"

#include <sys/resource.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace cosmic {

std::string discover_input(const std::string& explicit_path,
                           const std::vector<std::string>& names,
                           const std::vector<std::string>& directories) {
    if (!explicit_path.empty()) {
        std::error_code ec;
        return std::filesystem::exists(explicit_path, ec) ? explicit_path : std::string();
    }
    for (const auto& directory : directories) {
        for (const auto& name : names) {
            std::filesystem::path path = std::filesystem::path(directory) / name;
            std::error_code ec;
            if (std::filesystem::is_regular_file(path, ec)) return path.string();
        }
    }
    return {};
}

} // namespace cosmic

namespace {

double peak_rss_mib() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmHWM:", 0) == 0) {
            long kb = 0;
            if (std::sscanf(line.c_str(), "VmHWM: %ld kB", &kb) == 1 && kb > 0) {
                return static_cast<double>(kb) / 1024.0;
            }
        }
    }
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0.0;
#if defined(__APPLE__)
    return static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
#else
    return static_cast<double>(usage.ru_maxrss) / 1024.0;
#endif
}

void usage() {
    std::cerr
        << "用法: cosmic_rate --windows FILE --events FILE [--reference FILE]\n"
        << "                 [--out DIR] [--quiet]\n"
        << "位置参数也可按 windows events [reference] 顺序给出。\n";
}

} // namespace

int main(int argc, char** argv) {
    cosmic::RunOptions options;
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto take = [&](std::string& target) -> bool {
            if (i + 1 >= argc) {
                std::cerr << "参数缺少值: " << arg << "\n";
                return false;
            }
            target = argv[++i];
            return true;
        };
        if (arg == "--windows" || arg == "--window-table") {
            if (!take(options.windows_path)) return 2;
        } else if (arg == "--events" || arg == "--event-table") {
            if (!take(options.events_path)) return 2;
        } else if (arg == "--reference" || arg == "--reference-table") {
            if (!take(options.reference_path)) return 2;
        } else if (arg == "--out" || arg == "--output-dir" || arg == "--output") {
            if (!take(options.output_dir)) return 2;
        } else if (arg == "--quiet" || arg == "-q") {
            options.quiet = true;
        } else if (arg == "--help" || arg == "-h") {
            usage();
            return 0;
        } else if (!arg.empty() && arg[0] == '-') {
            std::cerr << "未知参数: " << arg << "\n";
            usage();
            return 2;
        } else {
            positional.push_back(arg);
        }
    }
    if (!positional.empty() && options.windows_path.empty()) options.windows_path = positional[0];
    if (positional.size() > 1 && options.events_path.empty()) options.events_path = positional[1];
    if (positional.size() > 2 && options.reference_path.empty()) options.reference_path = positional[2];
    if (positional.size() > 3) {
        usage();
        return 2;
    }

    const bool windows_explicit = !options.windows_path.empty();
    const bool events_explicit = !options.events_path.empty();
    const bool reference_explicit = !options.reference_path.empty();
    const std::vector<std::string> search_dirs = {".", "data", "input", "fixtures"};
    const std::vector<std::string> window_names = {
        "windows.csv", "windows.tsv", "windows.txt", "window_table.csv",
        "detection_windows.csv", "probe_windows.csv", "探测窗口.csv", "窗口表.csv"};
    const std::vector<std::string> event_names = {
        "events.csv", "events.tsv", "events.jsonl", "events.txt", "event_table.csv",
        "event_ledger.csv", "cosmic_events.csv", "事件表.csv", "事件明细.csv"};
    const std::vector<std::string> reference_names = {
        "reference.csv", "reference.tsv", "reference_windows.csv",
        "reference_rates.csv", "reference_ledger.csv", "review_reference.csv",
        "参考清单.csv", "复核清单.csv"};

    options.windows_path = cosmic::discover_input(options.windows_path, window_names, search_dirs);
    options.events_path = cosmic::discover_input(options.events_path, event_names, search_dirs);
    if ((windows_explicit && options.windows_path.empty()) ||
        (events_explicit && options.events_path.empty())) {
        std::cerr << "指定的窗口表或事件表不存在。\n";
        return 2;
    }
    if (!options.reference_path.empty()) {
        options.reference_path = cosmic::discover_input(
            options.reference_path, reference_names, search_dirs);
        if (reference_explicit && options.reference_path.empty()) {
            std::cerr << "指定的参考清单不存在。\n";
            return 2;
        }
    } else {
        options.reference_path = cosmic::discover_input({}, reference_names, search_dirs);
    }
    if (options.windows_path.empty() || options.events_path.empty()) {
        std::cerr << "未找到探测窗口表或事件表；请用 --windows/--events 指定。\n";
        return 2;
    }

    auto begin = std::chrono::steady_clock::now();
    cosmic::Analysis analysis = cosmic::analyze(options);
    if (!analysis.ok) {
        std::cerr << "处理失败: " << analysis.error << "\n";
        return 2;
    }
    auto after_analysis = std::chrono::steady_clock::now();
    double elapsed = std::chrono::duration<double>(after_analysis - begin).count();
    analysis.performance.elapsed_seconds = elapsed;
    analysis.performance.peak_rss_mib = peak_rss_mib();
    analysis.performance.events_per_second =
        elapsed > 0.0
            ? static_cast<double>(analysis.accounting.input_events) / elapsed
            : 0.0;
    analysis.performance.combo_a = elapsed <= 90.0 && analysis.performance.peak_rss_mib <= 384.0;
    analysis.performance.combo_b = elapsed <= 150.0 && analysis.performance.peak_rss_mib <= 256.0;
    analysis.performance.passed = analysis.performance.combo_a || analysis.performance.combo_b;
    analysis.checks.performance_pass = analysis.performance.passed;
    analysis.checks.all_core_checks_pass =
        analysis.checks.all_core_checks_pass && analysis.checks.performance_pass;

    std::string output_error;
    cosmic::write_outputs(analysis, options.output_dir, output_error);
    if (!output_error.empty()) {
        std::cerr << "写输出失败: " << output_error << "\n";
        return 2;
    }
    if (!options.quiet) {
        std::cout << "cosmic_rate: windows=" << analysis.windows.size()
                  << " events=" << analysis.accounting.input_events
                  << " headline_rate=" << analysis.sensitivity.headline_batch_rate_hz
                  << " Hz elapsed=" << analysis.performance.elapsed_seconds
                  << " s peak_rss=" << analysis.performance.peak_rss_mib << " MiB\n";
        std::cout << "  reference_within_1pct=" << analysis.comparison.within_1pct
                  << "/" << analysis.comparison.compared_windows
                  << " missing_assignments=" << analysis.accounting.missing_assignments
                  << " unusable=" << analysis.unusable_counts.size();
        std::uint64_t unusable = 0;
        for (const auto& item : analysis.unusable_counts) unusable += item.second;
        std::cout << " (" << unusable << " windows)"
                  << " isolated=";
        std::uint64_t isolated = 0;
        for (const auto& window : analysis.windows) isolated += window.isolated ? 1 : 0;
        std::cout << isolated << "\n";
        std::cout << "  business_checks="
                  << (analysis.checks.all_core_checks_pass ? "pass" : "fail")
                  << " outputs=" << options.output_dir << "\n";
    }
    if (!analysis.checks.all_core_checks_pass) return 1;
    return 0;
}
