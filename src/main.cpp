#include "delivery/parser.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <sys/resource.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace delivery;

namespace {

enum class FeedMode { File, Byte, ExactBytes, Chunk };

struct Options {
    std::string input;
    std::string outDir = "artifacts/delivery";
    std::string manifest;
    FeedMode feed = FeedMode::Chunk;
    size_t feedBytes = 1024u * 1024u;
    bool naturalSort = true;
    bool includeRaw = true;
    bool rescan = false;
    bool unlinkConsumed = false;
    uint64_t statusEvery = 4u * 1024u * 1024u;
    unsigned pauseMsAfterFile = 0;
    bool failOnError = false;
};

struct Warning {
    std::string category;
    std::string file;
    std::string message;
};

void usage(const char* argv0) {
    std::cerr
        << "usage: " << argv0 << " [options] <rotation-dir-or-stream> [out-dir]\n"
        << "       " << argv0 << " [options] --input <dir> --out <dir>\n\n"
        << "options:\n"
        << "  --input,-i PATH        rotation directory, stream file, or - for stdin\n"
        << "  --out,-o DIR           output directory (default artifacts/delivery)\n"
        << "  --manifest FILE        explicit ordered file list (one path per line)\n"
        << "  --feed MODE            file|byte|bytes:N|chunk:N (N bytes or KiB)\n"
        << "  --sort MODE            natural|lex (default natural)\n"
        << "  --raw, --no-raw        include/exclude exact record bytes (default raw)\n"
        << "  --rescan               pick up rotation files created while running\n"
        << "  --unlink-consumed      unlink each input after opening/reading it\n"
        << "  --status-every N       write live pending snapshot every N bytes\n"
        << "  --pause-ms-after-file N  test hook: pause between rotation files\n"
        << "  --fail-on-error        exit 1 if any malformed/unclosed delivery exists\n"
        << "  --help                 show this help\n\n"
        << "outputs: deliveries.jsonl, errors.jsonl, pending.jsonl,\n"
        << "         pending-history.jsonl, summary.json\n";
}

bool parseSize(std::string_view s, size_t* out) {
    if (s.empty()) return false;
    size_t value = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<size_t>(c - '0');
    }
    *out = value;
    return true;
}

bool parseFeed(std::string_view value, Options* opt) {
    if (value == "auto") {
        opt->feed = FeedMode::Chunk;
        opt->feedBytes = 1024u * 1024u;
        return true;
    }
    if (value == "file") {
        opt->feed = FeedMode::File;
        opt->feedBytes = 0;
        return true;
    }
    if (value == "byte" || value == "1") {
        opt->feed = FeedMode::Byte;
        opt->feedBytes = 1;
        return true;
    }
    if (value.rfind("bytes:", 0) == 0) {
        size_t n = 0;
        if (!parseSize(value.substr(6), &n) || n == 0) return false;
        opt->feed = FeedMode::ExactBytes;
        opt->feedBytes = n;
        return true;
    }
    if (value.rfind("chunk:", 0) == 0) {
        size_t n = 0;
        if (!parseSize(value.substr(6), &n) || n == 0) return false;
        opt->feed = FeedMode::Chunk;
        opt->feedBytes = n * 1024u;
        return true;
    }
    return false;
}

bool parseArgs(int argc, char** argv, Options* opt) {
    std::vector<std::string> positional;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << name << "\n";
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--help" || a == "-h") {
            usage(argv[0]);
            std::exit(0);
        } else if (a == "--input" || a == "-i") {
            opt->input = need("--input");
        } else if (a == "--out" || a == "-o") {
            opt->outDir = need("--out");
        } else if (a == "--manifest") {
            opt->manifest = need("--manifest");
        } else if (a == "--feed") {
            if (!parseFeed(need("--feed"), opt)) {
                std::cerr << "invalid --feed value\n";
                return false;
            }
        } else if (a.rfind("--feed=", 0) == 0) {
            if (!parseFeed(a.substr(7), opt)) return false;
        } else if (a == "--sort") {
            std::string v = need("--sort");
            if (v == "lex") opt->naturalSort = false;
            else if (v == "natural") opt->naturalSort = true;
            else return false;
        } else if (a == "--raw") {
            opt->includeRaw = true;
        } else if (a == "--no-raw") {
            opt->includeRaw = false;
        } else if (a == "--rescan") {
            opt->rescan = true;
        } else if (a == "--unlink-consumed") {
            opt->unlinkConsumed = true;
        } else if (a == "--status-every") {
            size_t n = 0;
            if (!parseSize(need("--status-every"), &n) || n == 0) return false;
            opt->statusEvery = n;
        } else if (a == "--pause-ms-after-file") {
            size_t n = 0;
            if (!parseSize(need("--pause-ms-after-file"), &n)) return false;
            opt->pauseMsAfterFile = static_cast<unsigned>(std::min<size_t>(n, 3600000));
        } else if (a == "--fail-on-error") {
            opt->failOnError = true;
        } else if (!a.empty() && a[0] == '-') {
            std::cerr << "unknown option: " << a << "\n";
            return false;
        } else {
            positional.push_back(std::move(a));
        }
    }
    if (!positional.empty()) {
        if (opt->input.empty()) opt->input = positional[0];
        else positional.insert(positional.begin(), opt->input);
    }
    if (positional.size() >= 2 && opt->outDir == "artifacts/delivery") {
        opt->outDir = positional[1];
    }
    if (positional.size() >= 3) {
        if (!parseFeed(positional.back(), opt)) return false;
    }
    return true;
}

bool isDigits(std::string_view s, size_t begin = 0, size_t end = 0) {
    if (end == 0) end = s.size();
    if (begin >= end) return false;
    for (size_t i = begin; i < end; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) return false;
    }
    return true;
}

int naturalCompare(std::string_view a, std::string_view b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (std::isdigit(static_cast<unsigned char>(a[i])) &&
            std::isdigit(static_cast<unsigned char>(b[j]))) {
            size_t ai = i, bj = j;
            while (ai < a.size() && std::isdigit(static_cast<unsigned char>(a[ai]))) ++ai;
            while (bj < b.size() && std::isdigit(static_cast<unsigned char>(b[bj]))) ++bj;
            size_t alen = ai - i, blen = bj - j;
            if (alen != blen) return alen < blen ? -1 : 1;
            int c = a.substr(i, alen).compare(b.substr(j, blen));
            if (c != 0) return c < 0 ? -1 : 1;
            i = ai;
            j = bj;
            continue;
        }
        unsigned char ac = static_cast<unsigned char>(a[i++]);
        unsigned char bc = static_cast<unsigned char>(b[j++]);
        if (ac != bc) return ac < bc ? -1 : 1;
    }
    if (i < a.size()) return 1;
    if (j < b.size()) return -1;
    return 0;
}

bool excludedName(const fs::path& p) {
    std::string name = p.filename().string();
    if (name.empty() || name[0] == '.') return true;
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    static const std::set<std::string> kMeta = {
        ".json", ".jsonl", ".md", ".txt", ".py", ".cpp", ".hpp", ".h", ".o",
        ".a", ".so", ".exe", ".tmp", ".swp", ".log2", ".expected"};
    if (kMeta.count(ext)) return true;
    // Recognised rotation spellings, or a purely numeric suffix such as .0007.
    if (ext == ".log" || ext == ".sdr" || ext == ".stream" || ext == ".rot" ||
        ext == ".part" || ext == ".data" || ext == ".dat") {
        return false;
    }
    std::string stem = p.stem().string();
    if (!ext.empty() && isDigits(ext, 1)) return false;
    if (isDigits(stem) || (stem.find("rotation") != std::string::npos) ||
        (stem.find("segment") != std::string::npos) ||
        (stem.find("part") != std::string::npos)) {
        return false;
    }
    // In a dedicated corpus directory, extensionless files are normally data.
    return !ext.empty();
}

std::vector<std::string> listRotationFiles(const fs::path& dir, bool natural,
                                           const fs::path& outputDir) {
    std::vector<std::string> files;
    std::error_code ec;
    fs::path canonicalOut;
    if (!outputDir.empty()) canonicalOut = fs::weakly_canonical(outputDir, ec);
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec) || ec) continue;
        fs::path p = entry.path();
        std::error_code cec;
        fs::path cp = fs::weakly_canonical(p, cec);
        if (!canonicalOut.empty() && !cec &&
            cp.string().rfind(canonicalOut.string() + "/", 0) == 0) {
            continue;
        }
        if (excludedName(p)) continue;
        files.push_back(p.string());
    }
    if (natural) {
        std::sort(files.begin(), files.end(), [](const std::string& a, const std::string& b) {
            int c = naturalCompare(fs::path(a).filename().string(),
                                   fs::path(b).filename().string());
            return c < 0 || (c == 0 && a < b);
        });
    } else {
        std::sort(files.begin(), files.end());
    }
    return files;
}

std::vector<std::string> readManifest(const std::string& path) {
    std::ifstream in(path);
    std::vector<std::string> files;
    std::string line;
    fs::path base = fs::path(path).parent_path();
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        if (line[first] == '#') continue;
        std::string p = line.substr(first);
        fs::path candidate(p);
        if (!candidate.is_absolute() && !fs::exists(candidate)) {
            candidate = base / candidate;
        }
        files.push_back(candidate.string());
    }
    return files;
}

std::string chooseDefaultInput() {
    static const char* kCandidates[] = {
        "corpus/rotations", "rotations", "logs", "data/rotations", "input",
        "corpus", "data", "work/in"};
    for (const char* c : kCandidates) {
        std::error_code ec;
        if (fs::is_directory(c, ec)) return c;
    }
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(".", ec)) {
        if (ec) break;
        if (entry.is_regular_file(ec) && !excludedName(entry.path())) return ".";
    }
    return {};
}

bool writePendingSnapshot(Parser& parser, const std::string& outDir,
                          std::ostream* history, const std::string& event,
                          const std::string& file, uint64_t logical,
                          uint64_t snapshotIndex) {
    const fs::path pendingPath = fs::path(outDir) / "pending.jsonl";
    const fs::path tmpPath = fs::path(outDir) / "pending.jsonl.tmp";
    std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    parser.writePendingJsonl(out);
    out.flush();
    out.close();
    std::error_code ec;
    fs::rename(tmpPath, pendingPath, ec);
    if (ec) return false;

    if (history) {
        std::ostringstream pending;
        parser.writePendingJsonl(pending);
        std::string all = pending.str();
        *history << "{\"event\":";
        *history << '"' << event << "\",\"snapshot_index\":" << snapshotIndex
                 << ",\"file\":";
        delivery::writeJsonString(*history, file);
        *history << ",\"logical\":" << logical << ",\"pending\":[";
        bool first = true;
        std::istringstream lines(all);
        std::string line;
        while (std::getline(lines, line)) {
            if (line.empty()) continue;
            if (!first) *history << ',';
            first = false;
            *history << line;
        }
        *history << "]}\n";
        history->flush();
    }
    return true;
}

struct ReadStats {
    uint64_t bytesRead = 0;
    std::string error;
};

ReadStats feedFd(int fd, uint64_t expectedSize, Parser& parser,
                 const Options& opt, uint64_t* globalLogical,
                 uint64_t* lastSnapshot, const std::string& outDir,
                 std::ostream* history, uint64_t* snapshotIndex,
                 const std::string& fileName) {
    ReadStats rs;
    std::vector<char> buf(1024u * 1024u);
    while (true) {
        ssize_t got = ::read(fd, buf.data(), buf.size());
        if (got < 0) {
            if (errno == EINTR) continue;
            rs.error = std::strerror(errno);
            break;
        }
        if (got == 0) break;
        size_t n = static_cast<size_t>(got);
        if (opt.feed == FeedMode::Byte) {
            for (size_t i = 0; i < n; ++i) parser.feed(buf.data() + i, 1);
        } else if (opt.feed == FeedMode::ExactBytes || opt.feed == FeedMode::Chunk) {
            size_t off = 0;
            while (off < n) {
                size_t take = std::min(opt.feedBytes ? opt.feedBytes : n, n - off);
                parser.feed(buf.data() + off, take);
                off += take;
            }
        } else {
            parser.feed(buf.data(), n);
        }
        rs.bytesRead += n;
        *globalLogical += n;
        if (opt.statusEvery != 0 && *globalLogical - *lastSnapshot >= opt.statusEvery) {
            writePendingSnapshot(parser, outDir, history, "byte_interval",
                                 fileName, *globalLogical, ++(*snapshotIndex));
            *lastSnapshot = *globalLogical;
        }
    }
    if (expectedSize != UINT64_MAX && rs.bytesRead != expectedSize) {
        if (rs.error.empty()) rs.error = "file size changed while reading";
    }
    return rs;
}

uint64_t peakRssKiB() {
    struct rusage ru {};
    if (getrusage(RUSAGE_SELF, &ru) != 0) return 0;
    return static_cast<uint64_t>(ru.ru_maxrss);
}

} // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!parseArgs(argc, argv, &opt)) {
        usage(argv[0]);
        return 2;
    }
    if (opt.input.empty()) opt.input = chooseDefaultInput();
    if (opt.input.empty()) {
        std::cerr << "no input rotation directory or stream given\n";
        usage(argv[0]);
        return 2;
    }

    std::error_code ec;
    fs::create_directories(opt.outDir, ec);
    if (ec) {
        std::cerr << "cannot create output directory: " << ec.message() << "\n";
        return 2;
    }

    const fs::path recPath = fs::path(opt.outDir) / "deliveries.jsonl";
    const fs::path errPath = fs::path(opt.outDir) / "errors.jsonl";
    const fs::path pendPath = fs::path(opt.outDir) / "pending.jsonl";
    const fs::path histPath = fs::path(opt.outDir) / "pending-history.jsonl";
    const fs::path sumPath = fs::path(opt.outDir) / "summary.json";

    std::ofstream deliveries(recPath, std::ios::binary | std::ios::trunc);
    std::ofstream errors(errPath, std::ios::binary | std::ios::trunc);
    std::ofstream history(histPath, std::ios::binary | std::ios::trunc);
    if (!deliveries || !errors || !history) {
        std::cerr << "cannot open output files\n";
        return 2;
    }
    static char recBuf[1024u * 1024u];
    static char errBuf[1024u * 1024u];
    static char histBuf[256u * 1024u];
    deliveries.rdbuf()->pubsetbuf(recBuf, sizeof(recBuf));
    errors.rdbuf()->pubsetbuf(errBuf, sizeof(errBuf));
    history.rdbuf()->pubsetbuf(histBuf, sizeof(histBuf));

    ParserOptions popt;
    popt.includeRaw = opt.includeRaw;
    Parser parser(&deliveries, &errors, popt);

    std::vector<Warning> warnings;
    std::set<std::string> processed;
    uint64_t logical = 0;
    uint64_t lastSnapshot = 0;
    uint64_t snapshotIndex = 0;
    std::vector<std::string> pendingFiles;
    bool inputIsFile = false;
    bool inputIsStdin = (opt.input == "-");

    if (inputIsStdin) {
        inputIsFile = true;
        pendingFiles.push_back("-");
    } else {
        struct stat st {};
        if (::stat(opt.input.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            inputIsFile = true;
            pendingFiles.push_back(opt.input);
        } else if (::stat(opt.input.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            if (!opt.manifest.empty()) {
                pendingFiles = readManifest(opt.manifest);
            } else {
                pendingFiles = listRotationFiles(opt.input, opt.naturalSort, opt.outDir);
            }
        } else {
            std::cerr << "input does not exist or is not a file/directory: "
                      << opt.input << "\n";
            return 2;
        }
    }

    if (inputIsFile && opt.manifest.empty()) {
        // Keep a single stream in the list prepared above.
    }

    const auto startTime = std::chrono::steady_clock::now();
    size_t cursor = 0;
    bool stdinDone = false;
    while (true) {
        while (cursor < pendingFiles.size()) {
            std::string path = pendingFiles[cursor++];
            std::error_code pce;
            fs::path canonical = fs::weakly_canonical(path, pce);
            std::string key = pce ? path : canonical.string();
            if (!processed.insert(key).second) continue;

            int fd = -1;
            uint64_t size = 0;
            std::string displayName = path;
            if (inputIsStdin && pendingFiles.size() == 1 && path == "-") {
                fd = STDIN_FILENO;
                size = std::numeric_limits<uint64_t>::max();
                displayName = "<stdin>";
            } else {
                fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
                if (fd < 0) {
                    warnings.push_back({"OPEN_FAILED", path, std::strerror(errno)});
                    continue;
                }
                struct stat st {};
                if (::fstat(fd, &st) != 0) {
                    warnings.push_back({"STAT_FAILED", path, std::strerror(errno)});
                    ::close(fd);
                    continue;
                }
                size = static_cast<uint64_t>(st.st_size);
                displayName = fs::path(path).filename().string();
            }

            parser.beginFile(displayName, size, logical);
            if (opt.unlinkConsumed && fd != STDIN_FILENO) {
                // The descriptor keeps the bytes alive even if a retention
                // process removes the name at the rotation point.
                ::unlink(path.c_str());
            }
            ReadStats rs = feedFd(fd, inputIsStdin ? UINT64_MAX : size, parser,
                                  opt, &logical, &lastSnapshot,
                                  opt.outDir, &history, &snapshotIndex, displayName);
            if (fd != STDIN_FILENO) ::close(fd);
            if (!rs.error.empty()) {
                warnings.push_back({"READ_ERROR", path, rs.error});
            }
            if (!writePendingSnapshot(parser, opt.outDir, &history, "file_end",
                                      displayName, logical, ++snapshotIndex)) {
                warnings.push_back({"STATUS_WRITE_FAILED", opt.outDir,
                                    "cannot atomically update pending.jsonl"});
            }
            lastSnapshot = logical;
            if (opt.pauseMsAfterFile) {
                std::this_thread::sleep_for(std::chrono::milliseconds(opt.pauseMsAfterFile));
            }
            if (inputIsStdin) stdinDone = true;
        }

        if (!opt.rescan || inputIsFile || stdinDone) break;
        std::vector<std::string> again =
            opt.manifest.empty()
                ? listRotationFiles(opt.input, opt.naturalSort, opt.outDir)
                : readManifest(opt.manifest);
        bool added = false;
        for (const std::string& p : again) {
            std::error_code pce;
            fs::path canonical = fs::weakly_canonical(p, pce);
            std::string key = pce ? p : canonical.string();
            if (!processed.count(key)) {
                pendingFiles.push_back(p);
                added = true;
            }
        }
        if (!added) break;
    }

    parser.finish();
    writePendingSnapshot(parser, opt.outDir, &history, "stream_end", "<eof>",
                         logical, ++snapshotIndex);
    deliveries.flush();
    errors.flush();
    history.flush();
    const auto endTime = std::chrono::steady_clock::now();
    const double elapsed =
        std::chrono::duration<double>(endTime - startTime).count();
    const ParserStats& st = parser.stats();

    std::ofstream summary(sumPath, std::ios::binary | std::ios::trunc);
    if (!summary) {
        std::cerr << "cannot write summary\n";
        return 2;
    }
    summary << "{\"bytes\":" << st.bytes
            << ",\"files\":" << st.files
            << ",\"deliveries\":" << st.deliveries
            << ",\"errors\":" << st.errors
            << ",\"pending\":" << st.pending
            << ",\"raw_bytes\":" << st.rawBytes
            << ",\"max_line_bytes\":" << st.maxLineBytes
            << ",\"warnings\":" << warnings.size()
            << ",\"elapsed_seconds\":" << elapsed
            << ",\"peak_rss_kib\":" << peakRssKiB()
            << ",\"include_raw\":" << (opt.includeRaw ? "true" : "false")
            << ",\"feed\":";
    if (opt.feed == FeedMode::Byte) summary << "\"byte\"";
    else if (opt.feed == FeedMode::File) summary << "\"file\"";
    else summary << '"' << opt.feedBytes << '"';
    summary << ",\"input\":";
    delivery::writeJsonString(summary, opt.input);
    summary << "}\n";
    summary.flush();

    if (opt.failOnError && (st.errors != 0 || st.pending != 0)) return 1;
    return 0;
}
