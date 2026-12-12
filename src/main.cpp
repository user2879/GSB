#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "gsb/io.h"
#include "gsb/pipeline.h"
#include "gsb/results.h"

namespace {

struct Arguments {
    std::string command;
    std::map<std::string, std::vector<std::string>> values;
    std::map<std::string, bool> flags;
};

void usage(std::ostream& out) {
    out << "gsbk - immutable multi-channel dispatch kernel\n\n"
        << "Commands:\n"
        << "  run --batch FILE --out DIR [--notices FILE]... [--channels N]\n"
        << "      Parse one complete batch and publish an immutable snapshot.\n\n"
        << "  stage --spool DIR --chunk FILE [--offset N | --append]\n"
        << "      Stage one arbitrary byte interval. Offset mode accepts intervals\n"
        << "      in any order; append mode preserves call order.\n\n"
        << "  abort --spool DIR --file FILE\n"
        << "      Stage abort notices before finalization.\n\n"
        << "  finalize --spool DIR --out DIR [--channels N]\n"
        << "      Atomically publish all staged chunks and notices. Re-finalizing\n"
        << "      an already complete output never rewrites prior conclusions.\n\n"
        << "  query --out DIR --tag TAG\n"
        << "      Look up exactly one instruction tag. Unknown tags return an\n"
        << "      explicit NOT_REGISTERED conclusion.\n\n"
        << "  status --out DIR\n"
        << "      Print the immutable summary.json.\n\n"
        << "Batch row:     channel tag timeout [payload_length] payload_hex\n"
        << "Notice row:    [announce_seq] channel target_order truncate_pos\n"
        << "Notice key=:   channel=3 target_order=42 truncate_pos=7 announce_seq=1\n";
}

bool parse_args(int argc, char** argv, Arguments& args, std::string& error) {
    if (argc < 2) {
        error = "missing command";
        return false;
    }
    args.command = argv[1];
    for (int i = 2; i < argc; ++i) {
        std::string token = argv[i];
        if (token == "--quiet" || token == "--append" || token == "--help") {
            args.flags[token] = true;
            continue;
        }
        if (token.rfind("--", 0) != 0) {
            error = "unexpected positional argument: " + token;
            return false;
        }
        std::string key = token.substr(2);
        if (i + 1 >= argc) {
            error = "missing value for " + token;
            return false;
        }
        args.values[key].push_back(argv[++i]);
    }
    return true;
}

const std::string* one(const Arguments& args, const std::string& key) {
    auto found = args.values.find(key);
    if (found == args.values.end() || found->second.empty()) {
        return nullptr;
    }
    return &found->second.back();
}

bool parse_channel_limit(const Arguments& args, std::uint32_t& channels, std::string& error) {
    channels = 0;
    if (const std::string* value = one(args, "channels")) {
        if (!gsb::parse_u32(*value, channels) || channels == 0 || channels > gsb::kMaxChannels) {
            error = "--channels must be in 1..256";
            return false;
        }
    }
    return true;
}

int command_run(const Arguments& args) {
    const std::string* batch = one(args, "batch");
    const std::string* out = one(args, "out");
    std::string error;
    if (!batch || !out) {
        error = "run requires --batch and --out";
        std::cerr << "gsbk: " << error << '\n';
        return 2;
    }
    gsb::PipelineOptions options;
    options.output_directory = *out;
    options.direct_batch = *batch;
    options.quiet = args.flags.count("--quiet") != 0;
    if (!parse_channel_limit(args, options.channel_count, error)) {
        std::cerr << "gsbk: " << error << '\n';
        return 2;
    }
    auto found = args.values.find("notices");
    if (found != args.values.end()) {
        options.direct_notices = found->second;
    }
    const std::string spool = "/tmp/gsbk-run-" + std::to_string(::getpid()) + "-" +
                              std::to_string(
                                  std::chrono::steady_clock::now().time_since_epoch().count());
    options.spool_directory = spool;
    gsb::PipelineResult result = gsb::finalize(options);
    std::error_code ec;
    std::filesystem::remove_all(spool, ec);
    if (!result.ok) {
        std::cerr << "gsbk: " << result.error << '\n';
        return 2;
    }
    if (!options.quiet) {
        if (result.already_finalized) {
            std::cout << "{\"ok\":true,\"already_finalized\":true}\n";
        } else {
            std::cout << "{\"ok\":true,\"instructions\":" << result.instructions
                      << ",\"notices\":" << result.notices
                      << ",\"applied_notices\":" << result.applied_notices
                      << ",\"ineffective_notices\":" << result.ineffective_notices
                      << ",\"elapsed_ms\":" << result.elapsed_ms << "}\n";
        }
    }
    return 0;
}

int command_stage(const Arguments& args) {
    const std::string* spool = one(args, "spool");
    const std::string* chunk = one(args, "chunk");
    std::string error;
    if (!spool || !chunk) {
        error = "stage requires --spool and --chunk";
        std::cerr << "gsbk: " << error << '\n';
        return 2;
    }
    bool use_offset = false;
    std::uint64_t offset = 0;
    if (const std::string* value = one(args, "offset")) {
        if (!gsb::parse_u64(*value, offset)) {
            std::cerr << "gsbk: invalid --offset\n";
            return 2;
        }
        use_offset = true;
    }
    if (args.flags.count("--append") && use_offset) {
        std::cerr << "gsbk: choose --offset or --append, not both\n";
        return 2;
    }
    int code = gsb::stage_chunk(*spool, *chunk, offset, use_offset, error);
    if (code != 0) {
        std::cerr << "gsbk: " << error << '\n';
        return code;
    }
    if (!args.flags.count("--quiet")) {
        std::cout << "{\"ok\":true,\"staged\":true}\n";
    }
    return 0;
}

int command_abort(const Arguments& args) {
    const std::string* spool = one(args, "spool");
    const std::string* file = one(args, "file");
    std::string error;
    if (!spool || !file) {
        error = "abort requires --spool and --file";
        std::cerr << "gsbk: " << error << '\n';
        return 2;
    }
    int code = gsb::stage_notices(*spool, *file, error);
    if (code != 0) {
        std::cerr << "gsbk: " << error << '\n';
        return code;
    }
    if (!args.flags.count("--quiet")) {
        std::cout << "{\"ok\":true,\"staged\":true}\n";
    }
    return 0;
}

int command_finalize(const Arguments& args) {
    const std::string* spool = one(args, "spool");
    const std::string* out = one(args, "out");
    std::string error;
    if (!spool || !out) {
        error = "finalize requires --spool and --out";
        std::cerr << "gsbk: " << error << '\n';
        return 2;
    }
    gsb::PipelineOptions options;
    options.spool_directory = *spool;
    options.output_directory = *out;
    options.quiet = args.flags.count("--quiet") != 0;
    if (!parse_channel_limit(args, options.channel_count, error)) {
        std::cerr << "gsbk: " << error << '\n';
        return 2;
    }
    auto found = args.values.find("notices");
    if (found != args.values.end()) {
        options.direct_notices = found->second;
    }
    gsb::PipelineResult result = gsb::finalize(options);
    if (!result.ok) {
        std::cerr << "gsbk: " << result.error << '\n';
        return 2;
    }
    if (!options.quiet) {
        if (result.already_finalized) {
            std::cout << "{\"ok\":true,\"already_finalized\":true}\n";
        } else {
            std::cout << "{\"ok\":true,\"instructions\":" << result.instructions
                      << ",\"notices\":" << result.notices
                      << ",\"applied_notices\":" << result.applied_notices
                      << ",\"ineffective_notices\":" << result.ineffective_notices
                      << ",\"elapsed_ms\":" << result.elapsed_ms << "}\n";
        }
    }
    return 0;
}

int command_query(const Arguments& args) {
    const std::string* out = one(args, "out");
    const std::string* tag_text = one(args, "tag");
    std::string error;
    if (!out || !tag_text) {
        error = "query requires --out and --tag";
        std::cerr << "gsbk: " << error << '\n';
        return 2;
    }
    std::uint64_t tag = 0;
    if (!gsb::parse_u64(*tag_text, tag)) {
        std::cerr << "gsbk: invalid --tag\n";
        return 2;
    }
    std::string json;
    int code = gsb::query_tag(*out, tag, json, error);
    if (code != 0) {
        std::cerr << "gsbk: " << error << '\n';
        return code;
    }
    std::cout << json;
    return 0;
}

int command_status(const Arguments& args) {
    const std::string* out = one(args, "out");
    if (!out) {
        std::cerr << "gsbk: status requires --out\n";
        return 2;
    }
    std::ifstream summary(*out + "/summary.json", std::ios::binary);
    if (!summary) {
        std::cerr << "gsbk: snapshot is not finalized\n";
        return 2;
    }
    std::cout << summary.rdbuf();
    return summary ? 0 : 2;
}

}  // namespace

int main(int argc, char** argv) {
    Arguments args;
    std::string error;
    if (!parse_args(argc, argv, args, error)) {
        std::cerr << "gsbk: " << error << "\n\n";
        usage(std::cerr);
        return 2;
    }
    if (args.command == "--help" || args.command == "help" || args.flags.count("--help")) {
        usage(std::cout);
        return 0;
    }
    if (args.command == "run") {
        return command_run(args);
    }
    if (args.command == "stage") {
        return command_stage(args);
    }
    if (args.command == "abort" || args.command == "stage-notices") {
        return command_abort(args);
    }
    if (args.command == "finalize") {
        return command_finalize(args);
    }
    if (args.command == "query") {
        return command_query(args);
    }
    if (args.command == "status") {
        return command_status(args);
    }
    std::cerr << "gsbk: unknown command: " << args.command << "\n\n";
    usage(std::cerr);
    return 2;
}
