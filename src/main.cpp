#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <thread>

#include "engine.h"
#include "io.h"

using namespace bike;

namespace {

void usage() {
    std::cerr
        << "usage:\n"
        << "  bike_dispatch run <records> <queries> <out_report> "
           "[--threads N] [--default-capacity C]\n"
        << "  bike_dispatch verify <records> <queries> <expected_report> "
           "[--threads N]\n";
}

struct Args {
    std::string mode;
    std::string records;
    std::string queries;
    std::string out;
    int threads = static_cast<int>(std::thread::hardware_concurrency());
    int64_t default_capacity = 40;
};

Args parse_args(int argc, char** argv) {
    if (argc < 5) {
        usage();
        throw std::runtime_error("not enough arguments");
    }
    Args a;
    a.mode = argv[1];
    a.records = argv[2];
    a.queries = argv[3];
    a.out = argv[4];
    for (int i = 5; i < argc; ++i) {
        if (std::strcmp(argv[i], "--threads") == 0 && i + 1 < argc) {
            a.threads = std::max(1, std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--default-capacity") == 0 &&
                   i + 1 < argc) {
            a.default_capacity = std::atoll(argv[++i]);
        }
    }
    if (a.threads <= 0) a.threads = 1;
    return a;
}

} // namespace

int main(int argc, char** argv) try {
    Args args = parse_args(argc, argv);
    auto t0 = std::chrono::steady_clock::now();

    Engine engine;
    engine.load(args.records, args.queries, args.default_capacity);
    engine.run(args.threads);

    auto t1 = std::chrono::steady_clock::now();
    double ms =
        std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (args.mode == "run") {
        std::ofstream of(args.out, std::ios::binary);
        if (!of) throw std::runtime_error("cannot open output " + args.out);
        write_report(engine, of);
        std::cerr << "elapsed_ms=" << ms
                  << " stations=" << engine.station_count()
                  << " records=" << engine.record_count()
                  << " duplicates=" << engine.duplicate_count()
                  << " queries=" << engine.results().size() << "\n";
        return 0;
    }
    if (args.mode == "verify") {
        std::string report = render_report(engine);
        VerifyStats st = verify_report(report, args.out);
        std::cout << "checked_lines=" << st.checked_lines
                  << " mismatch_lines=" << st.mismatch_lines
                  << " checked_queries=" << st.checked_queries
                  << " mismatch_queries=" << st.mismatch_queries
                  << " elapsed_ms=" << ms << "\n";
        return st.ok() ? 0 : 2;
    }
    usage();
    return 1;
} catch (const std::exception& e) {
    std::cerr << "error: " << e.what() << "\n";
    return 1;
}
