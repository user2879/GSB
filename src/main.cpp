// Kernel entry point. Reads a corpus file and feeds the parser in a chosen
// chunking mode. The parsing result is independent of the mode; the mode only
// affects performance characteristics.
#include "parser.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>

using namespace tns;

namespace {

void usage(const char* argv0) {
    std::cerr << "usage: " << argv0
              << " <corpus> <projection.out> <final.out> <anomalies.out>"
              << " [byte|bytes:<n>|chunk:<sizeKiB>]\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 5) {
        usage(argv[0]);
        return 2;
    }
    const std::string corpusPath = argv[1];
    const std::string projPath = argv[2];
    const std::string finalPath = argv[3];
    const std::string anomPath = argv[4];
    bool byteMode = true;
    size_t chunkSize = 64 * 1024;
    if (argc >= 6) {
        std::string mode = argv[5];
        if (mode == "byte") {
            byteMode = true;
        } else if (mode.rfind("bytes:", 0) == 0) {
            // Arbitrary exact byte count (not rounded to KiB) so tests can
            // split the stream at any offset, including mid-escape points.
            byteMode = false;
            chunkSize = static_cast<size_t>(std::stoull(mode.substr(6)));
            if (chunkSize == 0) chunkSize = 1;
        } else if (mode.rfind("chunk:", 0) == 0) {
            byteMode = false;
            chunkSize = static_cast<size_t>(
                std::stoull(mode.substr(6)) * 1024ULL);
            if (chunkSize == 0) chunkSize = 64 * 1024;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    std::ifstream in(corpusPath, std::ios::binary);
    if (!in) {
        std::cerr << "cannot open corpus: " << corpusPath << '\n';
        return 2;
    }
    std::ofstream proj(projPath, std::ios::binary);
    std::ofstream finalOut(finalPath, std::ios::binary);
    std::ofstream anom(anomPath, std::ios::binary);
    if (!proj || !finalOut || !anom) {
        std::cerr << "cannot open output files\n";
        return 2;
    }
    // Large stream buffers keep burst-mode writes out of the hot path.
    static char projBuf[1 << 20];
    static char anomBuf[1 << 20];
    static char finalBuf[1 << 20];
    proj.rdbuf()->pubsetbuf(projBuf, sizeof(projBuf));
    anom.rdbuf()->pubsetbuf(anomBuf, sizeof(anomBuf));
    finalOut.rdbuf()->pubsetbuf(finalBuf, sizeof(finalBuf));

    Parser parser(&proj, &anom);
    constexpr size_t kIoBuf = 256 * 1024;
    std::string buffer;
    buffer.resize(kIoBuf);

    auto t0 = std::chrono::steady_clock::now();
    if (byteMode) {
        // Read in big blocks from disk but hand each byte to the parser, so
        // the parser genuinely advances one byte at a time.
        while (in) {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            std::streamsize got = in.gcount();
            for (std::streamsize i = 0; i < got; ++i) {
                parser.feed(buffer.data() + i, 1);
            }
        }
    } else {
        std::string carry;
        while (in) {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            std::streamsize got = in.gcount();
            if (got <= 0) break;
            carry.append(buffer.data(), static_cast<size_t>(got));
            size_t off = 0;
            while (carry.size() - off >= chunkSize) {
                parser.feed(carry.data() + off, chunkSize);
                off += chunkSize;
            }
            carry.erase(0, off);
        }
        if (!carry.empty()) parser.feed(carry.data(), carry.size());
    }
    parser.finish();
    proj.flush();
    anom.flush();
    parser.writeFinal(finalOut);
    finalOut.flush();
    auto t1 = std::chrono::steady_clock::now();

    double seconds =
        std::chrono::duration<double>(t1 - t0).count();
    const Counters& c = parser.counters();
    double mib = static_cast<double>(c.bytes) / (1024.0 * 1024.0);
    std::fprintf(stderr,
                 "bytes=%llu events=%llu anomalies=%llu incomplete=%llu "
                 "time=%.4fs throughput=%.2f MiB/s\n",
                 static_cast<unsigned long long>(c.bytes),
                 static_cast<unsigned long long>(c.projection_events),
                 static_cast<unsigned long long>(c.anomaly_count),
                 static_cast<unsigned long long>(c.incomplete_count),
                 seconds, mib / seconds);
    return 0;
}
