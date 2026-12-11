#include "delivery/parser.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace delivery;

namespace {

struct Result {
    std::string deliveries;
    std::string errors;
    std::string pending;
    ParserStats stats;
};

Result run(std::string_view bytes, const std::vector<size_t>& cuts,
           size_t feedSize, bool includeRaw = true) {
    std::ostringstream deliveries;
    std::ostringstream errors;
    ParserOptions opt;
    opt.includeRaw = includeRaw;
    Parser parser(&deliveries, &errors, opt);
    size_t fileStart = 0;
    uint64_t logical = 0;
    int fileNo = 0;
    std::vector<size_t> bounds = cuts;
    if (bounds.empty() || bounds.back() != bytes.size()) bounds.push_back(bytes.size());
    for (size_t cut : bounds) {
        if (cut < fileStart || cut > bytes.size()) continue;
        size_t size = cut - fileStart;
        parser.beginFile("part-" + std::to_string(fileNo++), size, logical);
        size_t off = fileStart;
        while (off < cut) {
            size_t n = std::min(feedSize == 0 ? size : feedSize, cut - off);
            parser.feed(bytes.data() + off, n);
            off += n;
        }
        logical += size;
        fileStart = cut;
    }
    parser.finish();
    std::ostringstream pending;
    parser.writePendingJsonl(pending);
    return Result{deliveries.str(), errors.str(), pending.str(), parser.stats()};
}

bool contains(std::string_view haystack, std::string_view needle) {
    return haystack.find(needle) != std::string_view::npos;
}

std::string_view kBasic =
    "@BEGIN|D\\ 1\n"
    "sample\\ name = \\u8840\\u6d46\\u6837\\u54c1\n"
    "solvent = 甲\\\\醇\n"
    "acq {\n"
    "  scan { mode = centroid; cycles = 3 }\n"
    "  empty {}\n"
    "  one { only = \\u4e00 }\n"
    "  nested {\n"
    "    emoji = \\uD83D\\uDD2D\n"
    "    path = C:\\\\data\\\\样品\n"
    "  }\n"
    "}\n"
    "@STATUS|injector|READY|进样器就绪\\|等待\n"
    "@STATUS|detector|BALANCING|检测器平衡中\n"
    "@END|COMPLETED\n";

void testBasicAndBoundaryInvariance() {
    Result baseline = run(kBasic, {}, kBasic.size());
    assert(baseline.stats.deliveries == 1);
    assert(baseline.stats.errors == 0);
    assert(baseline.deliveries.find("\"delivery_id\":\"D 1\"") != std::string::npos);
    assert(baseline.deliveries.find("\"sample name\":\"血浆样品\"") != std::string::npos);
    assert(baseline.deliveries.find("\"solvent\":\"甲\\\\醇\"") != std::string::npos);
    assert(baseline.deliveries.find("\"empty\":{}") != std::string::npos);
    assert(baseline.deliveries.find("\"only\":\"一\"") != std::string::npos);
    assert(baseline.deliveries.find("\"emoji\":\"🔭\"") != std::string::npos);
    assert(baseline.deliveries.find("\"end_status\":\"COMPLETED\"") != std::string::npos);
    assert(baseline.deliveries.find("\"source\":\"injector\"") != std::string::npos);

    for (size_t feed : {size_t(1), size_t(2), size_t(3), size_t(7), size_t(31)}) {
        Result r = run(kBasic, {}, feed);
        assert(r.deliveries == baseline.deliveries);
        assert(r.errors == baseline.errors);
        assert(r.pending == baseline.pending);
    }
    // Cuts through a multi-byte UTF-8 sequence and both surrogate escapes.
    for (size_t cut : {size_t(1), size_t(23), size_t(41), size_t(73),
                       size_t(120), size_t(kBasic.size() - 1)}) {
        if (cut == 0 || cut >= kBasic.size()) continue;
        Result a = run(kBasic, {cut}, 1);
        Result b = run(kBasic, {cut}, 5);
        Result c = run(kBasic, {cut}, kBasic.size());
        assert(a.deliveries == b.deliveries);
        assert(b.deliveries == c.deliveries);
        assert(a.deliveries.find("\"emoji\":\"🔭\"") != std::string::npos);
    }
}

void testBadEscapeDoesNotDiscardEarlierDelivery() {
    std::string input =
        "@BEGIN|OK-1\nk = v\n@END|DONE\n"
        "@BEGIN|BAD-1\nbad = x\\q\n@END|FAILED\n"
        "@BEGIN|OK-2\n中文 = 值\n@END|DONE\n";
    Result r = run(input, {31, input.size()}, 1);
    assert(r.stats.deliveries == 2);
    assert(r.stats.errors == 1);
    assert(contains(r.deliveries, "\"delivery_id\":\"OK-1\""));
    assert(contains(r.deliveries, "\"delivery_id\":\"OK-2\""));
    assert(!contains(r.deliveries, "BAD-1"));
    assert(contains(r.errors, "\"category\":\"BAD_ESCAPE\""));
    assert(contains(r.errors, "\"delivery_id\":\"BAD-1\""));
}

void testLoneSurrogateAndBadEnd() {
    std::string input =
        "@BEGIN|S-1\nk = \\uD800\n@END|DONE\n"
        "@BEGIN|E-1\nk = v\n@END\n";
    Result r = run(input, {}, 1);
    assert(r.stats.deliveries == 0);
    assert(r.stats.errors == 2);
    assert(contains(r.errors, "LONE_SURROGATE"));
    assert(contains(r.errors, "BAD_END"));
}

void testUnclosedPending() {
    std::string input =
        "@BEGIN|P-1\n"
        "acq {\n"
        "  sample = 中文样品\n";
    Result r = run(input, {20, input.size()}, 3);
    assert(r.stats.pending == 1);
    assert(contains(r.errors, "UNCLOSED_DELIVERY"));
    assert(contains(r.pending, "\"delivery_id\":\"P-1\""));
    assert(contains(r.pending, "\"current_file\":\"part-1\""));
}

void testInvalidUtf8() {
    std::string input = "@BEGIN|U-1\nk = ";
    input.push_back(static_cast<char>(0xC3));
    input += "\n@END|DONE\n";
    Result r = run(input, {}, 1);
    assert(r.stats.deliveries == 0);
    assert(contains(r.errors, "BAD_UTF8"));
}

} // namespace

int main() {
    testBasicAndBoundaryInvariance();
    testBadEscapeDoesNotDiscardEarlierDelivery();
    testLoneSurrogateAndBadEnd();
    testUnclosedPending();
    testInvalidUtf8();
    std::cout << "delivery parser tests passed\n";
    return 0;
}
