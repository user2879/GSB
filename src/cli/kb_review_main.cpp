#include <chrono>
#include <iostream>
#include <string>

#include "kb/engine.hpp"
#include "kb/parse.hpp"
#include "kb/report.hpp"

using namespace kb;

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) {
        std::cerr << "usage: kb_review <records.txt> <roster.txt> "
                     "<out_report.txt> [lab_reference.txt]\n";
        return 2;
    }
    std::string recordsPath = argv[1];
    std::string rosterPath = argv[2];
    std::string outPath = argv[3];
    std::string labPath = argc == 5 ? argv[4] : "";

    auto t0 = std::chrono::steady_clock::now();
    ReviewInputs inputs;
    inputs.records = parseRecords(recordsPath);
    inputs.roster = parseRoster(rosterPath);
    ReviewReport report = runReview(inputs);
    writeReport(outPath, report);
    auto t1 = std::chrono::steady_clock::now();
    double seconds =
        std::chrono::duration<double>(t1 - t0).count();

    std::cout << "combos=" << report.totalCombos()
              << " citable=" << report.citableCombos()
              << " non_citable=" << report.nonCitableCombos()
              << " global_n=" << report.global.n
              << " elapsed_s=" << seconds << "\n";

    if (!labPath.empty()) {
        LabFile lab = parseLabFile(labPath);
        ToleranceCheck tc = checkAgainstLab(report, lab);
        std::cout << "check: center_combo_mismatch=" << tc.centerMismatchCombo
                  << " center_global_mismatch=" << tc.centerMismatchGlobal
                  << " count_mismatch=" << tc.countMismatch
                  << " status_mismatch=" << tc.statusMismatch
                  << " pair_mismatch=" << tc.pairMismatch
                  << " width_cap_violation=" << tc.widthCapViolation
                  << " all_ok=" << (tc.allOk() ? 1 : 0) << "\n";
        return tc.allOk() ? 0 : 1;
    }
    return 0;
}
