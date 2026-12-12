// Targeted business-rule tests for the trickiest dispatch conditions.
#include "test_util.h"
#include <fstream>
#include <iostream>
#include <string>

#include "engine.h"
#include "io.h"

using namespace bike;

static void put(const std::string& p, const std::string& body) {
    std::ofstream(p) << body;
}
static const StationResult* at(const QueryResult& q, uint32_t sid) {
    for (auto& s : q.stations)
        if (s.sid == sid) return &s;
    return nullptr;
}

// Zero-capacity station: returns/borrows are excluded, minimum stays >= 0,
// and the station is flagged distinctly from disabled activity.
static void test_zero_capacity() {
    put("data/zc_r.txt",
        "META default_capacity 40\n"
        "1 10 ADJUST 0 1\n"
        "1 20 RETURN 5 1\n"
        "1 30 BORROW 2 1\n"
        "1 40 ADJUST 10 1\n"
        "1 50 RETURN 3 1\n");
    put("data/zc_q.txt", "QUERY 0 100 1\nQUERY 20 20 1\n");
    Engine e;
    e.load("data/zc_r.txt", "data/zc_q.txt", 40);
    e.run(1);
    const auto* s = at(e.results()[0], 1);
    CHECK(s->net == 3);
    CHECK(s->min_balance == 0);
    CHECK(!s->has_negative);
    // Zero-length window at a rejected-event second still answers explicitly.
    CHECK(e.results()[1].zero_length);
    const auto* z = at(e.results()[1], 1);
    CHECK(z->net == 0 && z->min_balance == 0);
    bool any_disabled = false;
    int zero_hits = 0;
    for (const Reject& r : e.rejects()) {
        if (r.disabled) any_disabled = true;
        else {
            CHECK(r.sid == 1);
            ++zero_hits;
        }
    }
    CHECK(zero_hits == 2 && !any_disabled);
    std::cout << "test_zero_capacity OK\n";
}

// Disabled-period borrows/returns are excluded but separately categorised,
// and the station resumes normally after ENABLE.
static void test_disabled() {
    put("data/d_r.txt",
        "META default_capacity 40\n"
        "2 10 RETURN 10 1\n"
        "2 20 DISABLE 0 1\n"
        "2 30 BORROW 4 1\n"
        "2 40 RETURN 2 1\n"
        "2 50 ENABLE 0 2\n"
        "2 60 BORROW 3 2\n");
    put("data/d_q.txt", "QUERY 0 100 2\n");
    Engine e;
    e.load("data/d_r.txt", "data/d_q.txt", 40);
    e.run(1);
    const auto* s = at(e.results()[0], 2);
    // +10 before disable, rejected activity ignored, -3 after enable.
    CHECK(s->net == 7);
    // Window starts at 0, so the carried-in starting balance 0 is the minimum.
    CHECK(s->min_balance == 0);
    bool saw_dis = false;
    for (const Reject& r : e.rejects()) {
        CHECK(r.disabled && r.sid == 2);
        saw_dis = true;
    }
    CHECK(saw_dis);
    std::cout << "test_disabled OK\n";
}

// A station queried in no query is summarised once in the batch overview and
// never leaks into any per-query output.
static void test_overview_isolation() {
    put("data/o_r.txt",
        "META default_capacity 40\n"
        "1 10 RETURN 5 1\n"
        "9 20 BORROW 1 1\n"); // station 9 never queried
    put("data/o_q.txt", "QUERY 0 100 1\n");
    Engine e;
    e.load("data/o_r.txt", "data/o_q.txt", 40);
    e.run(1);
    CHECK(e.results()[0].stations.size() == 1);
    CHECK(at(e.results()[0], 9) == nullptr);
    CHECK(e.overview().size() == 1);
    CHECK(e.overview()[0].sid == 9);
    CHECK(e.overview()[0].net_total == -1);
    std::cout << "test_overview_isolation OK\n";
}

// Negative minimum is attributed to the exact station and first second.
static void test_negative_attribution() {
    put("data/n_r.txt",
        "META default_capacity 40\n"
        "5 100 BORROW 3 1\n"
        "6 100 RETURN 2 1\n"
        "5 200 BORROW 5 1\n"); // station 5: -3 then -8
    put("data/n_q.txt", "QUERY 0 300 5 6\n");
    Engine e;
    e.load("data/n_r.txt", "data/n_q.txt", 40);
    e.run(1);
    const auto* s5 = at(e.results()[0], 5);
    const auto* s6 = at(e.results()[0], 6);
    CHECK(s5->min_balance == -8 && s5->has_negative &&
           s5->first_negative_ts == 100);
    // Carried-in starting balance is 0 before the t=100 return.
    CHECK(s6->min_balance == 0 && !s6->has_negative);
    std::cout << "test_negative_attribution OK\n";
}

int main() {
    test_zero_capacity();
    test_disabled();
    test_overview_isolation();
    test_negative_attribution();
    std::cout << "all edge tests passed\n";
}
