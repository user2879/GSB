#include "reed/batch.hpp"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include <exception>

#include <sys/stat.h>

namespace {

void print_usage(FILE* out, const char* program) {
    std::fprintf(out,
                 "reed_cli - canonical cyclic-start kernel for reed batches\n"
                 "\n"
                 "Usage:\n"
                 "  %s run --input BATCH --output RESULTS.jsonl [options]\n"
                 "  %s BATCH RESULTS.jsonl [SUMMARY.json]\n"
                 "\n"
                 "Options:\n"
                 "  --input PATH        Input batch text file (one sequence per line).\n"
                 "  --output PATH       Result file (JSONL by default, one record per id).\n"
                 "  --summary PATH      JSON summary (default: <output>.summary.json).\n"
                "  --format jsonl|tsv  Result format (default: jsonl).\n"
                "  --count-prefix      Sequence lines use \"<id> <count> <values...>\".\n"
                "  --threads N          Worker threads (default: auto, capped at 16).\n"
                "  -h, --help          Show this help.\n"
                 "  -V, --version       Print version.\n"
                 "\n"
                 "Batch format:\n"
                 "  Lines starting with '#' may carry 'sample_rate=Hz' and\n"
                 "  'target_frequency=Hz' assignments.  A 'BATCH' line with the same\n"
                 "  assignments is also accepted.  Every other line is a sequence:\n"
                 "  the first whitespace token is the position id and all remaining\n"
                 "  tokens are integer element symbols.  A line with only an id is an\n"
                 "  empty sequence.  Business anomalies never cause a non-zero exit.\n",
                 program, program);
}

}  // namespace

int run_main(int argc, char** argv) {
    reed::BatchOptions options;
    std::string summary_path;
    bool summary_explicit = false;
    std::vector<std::string> positional;
    int requested_threads = 0;

    int index = 1;
    if (argc > 1 && (std::strcmp(argv[1], "run") == 0)) {
        index = 2;
    }

    for (; index < argc; ++index) {
        const std::string argument = argv[index];
        auto need_value = [&](const char* option) -> std::string {
            if (index + 1 >= argc) {
                std::fprintf(stderr, "reed_cli: option %s requires a value\n",
                             option);
                print_usage(stderr, argv[0]);
                std::exit(2);
            }
            return std::string(argv[++index]);
        };

        if (argument == "-h" || argument == "--help") {
            print_usage(stdout, argv[0]);
            return 0;
        }
        if (argument == "-V" || argument == "--version") {
            std::printf("reed-kernel 1.0.0\n");
            return 0;
        }
        if (argument == "--input") {
            options.input_path = need_value("--input");
        } else if (argument == "--output") {
            options.output_path = need_value("--output");
        } else if (argument == "--summary") {
            summary_path = need_value("--summary");
            summary_explicit = true;
        } else if (argument == "--format") {
            const std::string value = need_value("--format");
            if (value == "tsv") {
                options.output_format = reed::OutputFormat::Tsv;
            } else if (value == "jsonl") {
                options.output_format = reed::OutputFormat::Jsonl;
            } else {
                std::fprintf(stderr,
                             "reed_cli: unknown format '%s' (expected jsonl|tsv)\n",
                             value.c_str());
                return 2;
            }
        } else if (argument == "--count-prefix") {
            options.count_prefix = true;
        } else if (argument == "--threads") {
            const std::string value = need_value("--threads");
            char* end = nullptr;
            const long parsed = std::strtol(value.c_str(), &end, 10);
            if (end == value.c_str() || *end != '\0' || parsed < 1) {
                std::fprintf(stderr,
                             "reed_cli: invalid --threads value '%s'\n",
                             value.c_str());
                return 2;
            }
            requested_threads = static_cast<int>(
                std::min<long>(parsed, 256));
        } else if (!argument.empty() && argument[0] == '-') {
            std::fprintf(stderr, "reed_cli: unknown option '%s'\n",
                         argument.c_str());
            print_usage(stderr, argv[0]);
            return 2;
        } else {
            positional.push_back(argument);
        }
    }

    if (options.input_path.empty() && options.output_path.empty()) {
        if (positional.size() >= 2) {
            options.input_path = positional[0];
            options.output_path = positional[1];
            if (positional.size() >= 3) {
                summary_path = positional[2];
                summary_explicit = true;
            }
        } else {
            print_usage(stderr, argv[0]);
            return 2;
        }
    } else if (options.input_path.empty() || options.output_path.empty()) {
        std::fprintf(stderr,
                     "reed_cli: both --input and --output are required\n");
        print_usage(stderr, argv[0]);
        return 2;
    }

    if (!summary_explicit) {
        summary_path = options.output_path + ".summary.json";
    }
    options.summary_path = summary_path;

    if (requested_threads > 0) {
        options.threads = requested_threads;
    } else {
        const char* env_threads = std::getenv("REED_THREADS");
        if (env_threads != nullptr && *env_threads != '\0') {
            char* end = nullptr;
            const long env_value = std::strtol(env_threads, &end, 10);
            if (end != env_threads && *end == '\0' && env_value >= 1) {
                options.threads = static_cast<int>(
                    std::min<long>(env_value, 256));
            }
        } else {
            // Adaptive default: tiny batches pay more in thread startup than
            // they gain from parallelism; large batches use the measured
            // sweet spot (four workers on the 8-physical-core target box).
            struct stat input_stat {};
            const bool small_input =
                ::stat(options.input_path.c_str(), &input_stat) == 0 &&
                static_cast<unsigned long long>(input_stat.st_size) <
                    4ull * 1024ull * 1024ull;
            if (small_input) {
                options.threads = 1;
            } else {
                unsigned hardware = std::thread::hardware_concurrency();
                if (hardware == 0) {
                    hardware = 4;
                }
                options.threads = static_cast<int>(
                    std::min<unsigned>(hardware, 4));
            }
        }
    }

    const reed::BatchReport report = reed::run_batch(options);
    std::cout << report.to_human_summary();

    if (!report.ok) {
        std::cerr << "reed_cli: " << report.error << '\n';
        return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    try {
        return run_main(argc, argv);
    } catch (const std::exception& exc) {
        std::fprintf(stderr, "reed_cli: fatal: %s\n", exc.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "reed_cli: fatal: unknown error\n");
        return 1;
    }
}
