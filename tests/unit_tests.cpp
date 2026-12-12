// Self-contained correctness tests for the dispatch kernel.
#include "test_util.h"
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>

#include "engine.h"
#include "io.h"

using namespace bike;

static std::string tmp_path(const char* name) {
    return std::string("data/") + name;
}

static void write_file(const std::string& p, const std::string& body) {
    std::ofstream f(p);
    f << body;
}

static const StationResult* find(const QueryResult& q, uint32_t sid) {
    for (const auto& s : q.stations)
        if (s.sid == sid) return &s;
    return nullptr;
}


// Hand-computed fixture covering borrow/return, negative attribution,
// zero-capacity exclusion, disabled-period exclusion and zero-length windows.
static void test_hand_fixture() {
    write_file(tmp_path("r.txt"),
               "META default_capacity 40\n"
               "1 10 RETURN 10 1\n"
               "1 20 BORROW 3 1\n"
               "1 30 BORROW 20 2\n"   // balance -13 -> violation
               "1 40 RETURN 30 2\n"   // balance 17, violation closes at 40
               "2 10 ADJUST 0 1\n"    // capacity -> 0
               "2 20 RETURN 5 1\n"    // rejected zero capacity
               "2 30 ADJUST 10 2\n"
               "2 40 RETURN 4 2\n"
               "3 10 DISABLE 0 1\n"
               "3 20 BORROW 2 1\n"    // rejected while disabled
               "3 30 ENABLE 0 2\n"
               "3 40 RETURN 6 2\n");
    write_file(tmp_path("q.txt"),
               "QUERY 10 50 1 2 3\n"
               "QUERY 10 10 1\n"      // zero length at t=10
               "QUERY 10 40 1\n"
               "QUERY 0 100 99\n");   // unknown station
    Engine e;
    e.load(tmp_path("r.txt"), tmp_path("q.txt"), 40);
    e.run(1);
    const auto& rs = e.results();
    CHECK(rs.size() == 4);

    const auto& q0 = rs[0];
    const auto* s1 = find(q0, 1);
    const auto* s2 = find(q0, 2);
    const auto* s3 = find(q0, 3);
    CHECK(s1 && s2 && s3);
    // [10,50): start balance at t=10 is 10, end balance before t=50 is 17.
    CHECK(s1->net == 7);
    CHECK(s1->min_balance == -13);
    CHECK(s1->has_negative && s1->first_negative_ts == 30);
    CHECK(s1->violations.size() == 1 && s1->violations[0].first == 30 &&
           s1->violations[0].second == 40);
    // Zero-capacity return excluded; only the later qty-4 return counts.
    CHECK(s2->net == 4 && s2->min_balance == 0);
    // Disabled borrow excluded; enabled return counts.
    CHECK(s3->net == 6 && s3->min_balance == 0);

    const auto* z = find(rs[1], 1);
    CHECK(rs[1].zero_length);
    CHECK(z->net == 0 && z->min_balance == 10 && !z->has_negative);
    CHECK(z->violations.empty());

    const auto* h = find(rs[2], 1);
    // [10,40): half-open excludes the t=40 return; end balance is -13 vs
    // start balance 10, but the t=10 return is included by the inclusive
    // lower endpoint, leaving net 7 over the counted changes.
    CHECK(h->net == 7);
    CHECK(h->min_balance == -13);

    const auto* u = find(rs[3], 99);
    CHECK(u && u->net == 0 && u->min_balance == 0);

    // Two distinct review categories, no mixing.
    bool saw_zero = false, saw_dis = false;
    for (const Reject& r : e.rejects()) {
        if (!r.disabled) {
            CHECK(r.sid == 2);
            saw_zero = true;
        } else {
            CHECK(r.sid == 3);
            saw_dis = true;
        }
    }
    CHECK(saw_zero && saw_dis);

    // Global violation ordering: only station 1 violates.
    CHECK(e.global_violations().size() == 1);
    CHECK(e.global_violations()[0].sid == 1);
    std::cout << "test_hand_fixture OK\n";
}

// Replaying an arbitrary arrival permutation must give identical reports.
static void test_order_independence() {
    std::string base =
        "META default_capacity 40\n"
        "5 100 RETURN 7 1\n"
        "5 100 BORROW 2 1\n"
        "5 100 RETURN 7 1\n"   // exact duplicate of first? differs by type
        "5 100 RETURN 7 1\n"   // exact duplicate -> removed
        "5 120 ADJUST 3 1\n"   // balance 12 > cap 3 -> violation
        "5 140 BORROW 10 2\n"
        "6 90 BORROW 1 1\n";
    write_file(tmp_path("r_a.txt"), base);
    std::string shuffled =
        "META default_capacity 40\n"
        "6 90 BORROW 1 1\n"
        "5 140 BORROW 10 2\n"
        "5 100 RETURN 7 1\n"
        "5 120 ADJUST 3 1\n"
        "5 100 BORROW 2 1\n"
        "5 100 RETURN 7 1\n"
        "5 100 RETURN 7 1\n";
    write_file(tmp_path("r_b.txt"), shuffled);
    write_file(tmp_path("q2.txt"), "QUERY 0 200 5 6\nQUERY 100 100 5\n");

    auto report = [](const char* r, const char* q, int threads) {
        Engine e;
        e.load(r, q, 40);
        e.run(threads);
        return render_report(e);
    };
    std::string a1 = report("data/r_a.txt", "data/q2.txt", 1);
    std::string b1 = report("data/r_b.txt", "data/q2.txt", 1);
    std::string b4 = report("data/r_b.txt", "data/q2.txt", 4);
    CHECK(a1 == b1);
    CHECK(a1 == b4);
    std::cout << "test_order_independence OK\n";
}


// Overlapping windows over the same station must stay self-consistent.
static void test_overlap_consistency() {
    std::string recs = "META default_capacity 40\n";
    for (int t = 0; t < 100; t += 10)
        recs += "7 " + std::to_string(t) + " RETURN 1 1\n";
    write_file(tmp_path("r3.txt"), recs);
    write_file(tmp_path("q3.txt"),
               "QUERY 0 50 7\nQUERY 40 90 7\nQUERY 0 90 7\n");
    Engine e;
    e.load("data/r3.txt", "data/q3.txt", 40);
    e.run(3);
    const auto* a = find(e.results()[0], 7);
    const auto* b = find(e.results()[1], 7);
    const auto* c = find(e.results()[2], 7);
    CHECK(a->net == 5 && b->net == 5 && c->net == 9);
    CHECK(a->min_balance == 1 && b->min_balance == 5);
    // Same endpoints must match across queries.
    CHECK(c->min_balance == 1);
    std::cout << "test_overlap_consistency OK\n";
}

int main() {
    test_hand_fixture();
    test_order_independence();
    test_overlap_consistency();
    std::cout << "all unit tests passed\n";
    return 0;
}
