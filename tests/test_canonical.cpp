#include "reed/canonical.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace {

// Independent obviously-correct reference: enumerate every rotation and keep
// the first strictly-smallest one (first-index tie break).
template <class T>
std::size_t brute_canonical(const std::vector<T>& a) {
    const std::size_t n = a.size();
    std::size_t best = 0;
    auto rotation = [&](std::size_t start) {
        std::vector<T> result;
        result.reserve(n);
        for (std::size_t k = 0; k < n; ++k) {
            result.push_back(a[(start + k) % n]);
        }
        return result;
    };
    std::vector<T> best_rotation = rotation(0);
    for (std::size_t start = 1; start < n; ++start) {
        std::vector<T> current = rotation(start);
        if (current < best_rotation) {
            best_rotation = std::move(current);
            best = start;
        }
    }
    return best;
}

template <class T>
void expect_matches_brute(const std::vector<T>& sequence) {
    const std::size_t expected = brute_canonical(sequence);
    const std::size_t actual = reed::canonical_start(sequence.data(),
                                                    sequence.size());
    EXPECT_EQ(actual, expected)
        << "sequence length " << sequence.size();

    // The rotation starting at the reported offset must be the minimum one.
    const std::size_t n = sequence.size();
    for (std::size_t other = 0; other < n; ++other) {
        for (std::size_t k = 0; k < n; ++k) {
            const T at_answer = sequence[(actual + k) % n];
            const T at_other = sequence[(other + k) % n];
            EXPECT_LE(at_answer, at_other) << "answer rotation is not minimal";
            if (at_answer != at_other) {
                break;
            }
        }
    }
}

}  // namespace

TEST(Canonical, SingleElementAlwaysZero) {
    const std::vector<int> cases[] = {{0}, {42}, {-7}, {INT32_MIN},
                                       {INT32_MAX}};
    for (const auto& sequence : cases) {
        EXPECT_EQ(reed::canonical_start(sequence), 0u);
    }
}

TEST(Canonical, AllEqualReturnsSmallestIndex) {
    for (int n = 1; n <= 64; ++n) {
        std::vector<int> sequence(n, 17);
        EXPECT_EQ(reed::canonical_start(sequence), 0u);
    }
}

TEST(Canonical, ExactPeriodicRepetition) {
    EXPECT_EQ(reed::canonical_start(std::vector<int>{0, 1, 0, 1}), 0u);
    EXPECT_EQ(reed::canonical_start(std::vector<int>{1, 0, 1, 0}), 1u);
    EXPECT_EQ(reed::canonical_start(
                  std::vector<int>{3, 1, 4, 3, 1, 4, 3, 1, 4}),
              1u);  // motif [1,4,3] starts at index 1
    // Period 3 motif with its own minimum at phase 2.
    const std::vector<int> base{5, 9, 2};
    std::vector<int> repeated;
    for (int rep = 0; rep < 4; ++rep) {
        repeated.insert(repeated.end(), base.begin(), base.end());
    }
    // Minimum rotation of [5,9,2] starts at motif index 2 -> global index 2.
    EXPECT_EQ(reed::canonical_start(repeated), 2u);
}

TEST(Canonical, NearPeriodicHeadTailDifferences) {
    // Repeating motif [0,1,2,3] with a few mutated samples at the head/tail.
    const std::vector<int> near1 = {0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 9};
    expect_matches_brute(near1);
    // The mutated tail makes the rotation at the last element promising.
    EXPECT_EQ(reed::canonical_start(near1), brute_canonical(near1));

    const std::vector<int> near2 = {7, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3,
                                     0, 1, 8};
    expect_matches_brute(near2);

    // Only the first few samples differ from an otherwise periodic run.
    std::vector<int> near3;
    const std::vector<int> motif = {4, 4, 1, 4};
    for (int rep = 0; rep < 20; ++rep) {
        near3.insert(near3.end(), motif.begin(), motif.end());
    }
    near3[0] = -100;
    near3[1] = -100;
    expect_matches_brute(near3);
}

TEST(Canonical, ExhaustiveSmallAlphabets) {
    long long checked = 0;
    for (int alphabet = 2; alphabet <= 3; ++alphabet) {
        const int max_length = alphabet == 2 ? 12 : 8;
        for (int n = 1; n <= max_length; ++n) {
            long long combinations = 1;
            for (int k = 0; k < n; ++k) {
                combinations *= alphabet;
            }
            for (long long mask = 0; mask < combinations; ++mask) {
                std::vector<int> sequence(n);
                long long value = mask;
                for (int k = 0; k < n; ++k) {
                    sequence[k] = static_cast<int>(value % alphabet);
                    value /= alphabet;
                }
                EXPECT_EQ(reed::canonical_start(sequence),
                          brute_canonical(sequence))
                    << "alphabet=" << alphabet << " n=" << n << " mask="
                    << mask;
                ++checked;
            }
        }
    }
    EXPECT_GT(checked, 15000);
}

TEST(Canonical, RandomSequencesMatchBrute) {
    std::mt19937 rng(20261211);
    for (int iteration = 0; iteration < 3000; ++iteration) {
        const int n = 1 + static_cast<int>(rng() % 220);
        const int alphabet = 1 + static_cast<int>(rng() % 8);
        std::vector<int> sequence(n);
        for (int& value : sequence) {
            value = static_cast<int>(rng() % static_cast<unsigned>(alphabet)) -
                    (alphabet <= 3 ? 1 : 0);
        }
        expect_matches_brute(sequence);
    }
}

TEST(Canonical, RotationInvariancePointsAtCanonicalElement) {
    std::mt19937 rng(777);
    for (int iteration = 0; iteration < 5000; ++iteration) {
        const int n = 1 + static_cast<int>(rng() % 200);
        std::vector<int> sequence(n);
        for (int& value : sequence) {
            value = static_cast<int>(rng() % 5) - 2;
        }
        const std::size_t answer_original = reed::canonical_start(sequence);
        const int shift = static_cast<int>(rng() % static_cast<unsigned>(n));
        std::vector<int> shifted(n);
        for (int k = 0; k < n; ++k) {
            shifted[k] = sequence[(shift + k) % n];
        }
        const std::size_t answer_shifted = reed::canonical_start(shifted);
        EXPECT_EQ(sequence[answer_original], shifted[answer_shifted]);
        // Both reported rotations must be minimal representatives.
        expect_matches_brute(shifted);
    }
}

TEST(Canonical, LongLinearScalingSanity) {
    // A length-8192 sequence built as a full repeated motif plus a short
    // partial tail is a near-periodic boundary case: the canonical start
    // shifts to the beginning of the trailing partial copy (index 8190),
    // which a naive "period alignment at 0" heuristic would miss.
    std::vector<int> sequence(8192);
    for (std::size_t k = 0; k < sequence.size(); ++k) {
        sequence[k] = static_cast<int>(k % 7);
    }
    EXPECT_EQ(reed::canonical_start(sequence), 8190u);
    sequence[8191] = -999;
    EXPECT_EQ(reed::canonical_start(sequence), 8191u);
    expect_matches_brute(sequence);
}
