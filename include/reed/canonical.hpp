#ifndef REED_CANONICAL_HPP
#define REED_CANONICAL_HPP

#include <cstddef>
#include <vector>

namespace reed {

// Canonical start of a sequence under cyclic equivalence.
//
// The canonical representative is the lexicographically smallest cyclic
// rotation of the element sequence.  When several rotations are identical
// (single element, all-equal, exact periodic repetition), the smallest
// starting index is returned, so the definition is deterministic and
// matches a first-minimum brute-force oracle.
//
// The algorithm is the linear-time two-pointer minimal-rotation search
// (O(n) comparisons, O(1) extra space).  It is exact for arbitrary signed
// integer element types and for near-periodic sequences whose head and
// tail differ by a few samples: unlike period/autocorrelation heuristics
// it never assumes an exact repeating period.
//
// Precondition: n > 0 and a points to at least n elements.
template <class T>
inline std::size_t canonical_start(const T* a, std::size_t n) noexcept {
    if (n <= 1) {
        return 0;
    }

    std::size_t i = 0;
    std::size_t j = 1;
    std::size_t matched = 0;
    // Comparison positions corresponding to (i + matched) mod n and
    // (j + matched) mod n.  They advance incrementally through the cyclic
    // sequence inside equal runs, which is cheaper than recomputing the
    // wrapped sum on every comparison.
    std::size_t pos_i = i;
    std::size_t pos_j = j;

    while (i < n && j < n && matched < n) {
        const T left = a[pos_i];
        const T right = a[pos_j];

        if (left == right) {
            ++matched;
            ++pos_i;
            if (pos_i == n) {
                pos_i = 0;
            }
            ++pos_j;
            if (pos_j == n) {
                pos_j = 0;
            }
            continue;
        }

        if (left > right) {
            // Rotation at i cannot be minimal: discard i .. i+matched.
            i = i + matched + 1;
            if (i == j) {
                ++i;
            }
        } else {
            // Rotation at j cannot be minimal: discard j .. j+matched.
            j = j + matched + 1;
            if (i == j) {
                ++j;
            }
        }
        matched = 0;
        pos_i = i;
        pos_j = j;
    }

    return i < j ? i : j;
}

template <class T>
inline std::size_t canonical_start(const std::vector<T>& sequence) noexcept {
    return canonical_start(sequence.data(), sequence.size());
}

}  // namespace reed

#endif  // REED_CANONICAL_HPP
