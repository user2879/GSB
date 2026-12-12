#include "gsb/partition.hpp"

#include <algorithm>
#include <queue>
#include <utility>
#include <vector>

namespace gsb {

namespace {
constexpr int kSpansPerThread = 8;
constexpr uint64_t kLongRowNnz = 48;
}  // namespace

RowPartition build_partition(const CsrMatrix& m, int num_threads) {
    if (num_threads < 1) num_threads = 1;
    RowPartition p;
    p.num_threads = num_threads;

    const uint64_t rows = m.rows;
    const uint64_t nnz = m.nnz();
    const int num_spans = std::max(1, num_threads * kSpansPerThread);

    // First cut rows into contiguous spans with (nearly) equal nnz cost.
    // A single row has at most 64 non-zeros, so no span can overshoot the
    // target by more than one row length; long rows are never split or
    // skipped. Greedy packing is input-order deterministic.
    const uint64_t target =
        std::max<uint64_t>(1, (nnz + num_spans - 1) / num_spans);

    struct Span {
        uint64_t lo;
        uint64_t hi;
        uint64_t cost;
    };
    std::vector<Span> spans;
    spans.reserve(static_cast<std::size_t>(num_spans) + rows / 64);
    uint64_t begin = 0;
    uint64_t cost = 0;
    for (uint64_t r = 0; r < rows; ++r) {
        const uint64_t rc = m.row_ptr[r + 1] - m.row_ptr[r];
        if (r > begin && cost + rc > target) {
            spans.push_back({begin, r, cost});
            begin = r;
            cost = 0;
        }
        cost += rc;
    }
    if (begin < rows) spans.push_back({begin, rows, cost});

    // Assign spans to threads with a min-heap on accumulated cost (LPT).
    // Ties break on thread id, so the assignment is fully deterministic and
    // independent of thread timing. Each thread keeps its spans in row order.
    std::vector<uint64_t> thread_cost(num_threads, 0);
    std::vector<std::vector<std::pair<uint64_t, uint64_t>>> thread_spans(
        num_threads);
    using HeapItem = std::pair<uint64_t, int>;  // (cost, thread)
    std::priority_queue<HeapItem, std::vector<HeapItem>,
                        std::greater<HeapItem>>
        heap;
    for (int t = 0; t < num_threads; ++t) heap.push({0, t});

    for (const auto& s : spans) {
        const auto top = heap.top();
        heap.pop();
        const int t = top.second;
        thread_spans[t].push_back({s.lo, s.hi});
        thread_cost[t] += s.cost;
        heap.push({thread_cost[t], t});
    }

    p.span_begin.assign(num_threads + 1, 0);
    for (int t = 0; t < num_threads; ++t) {
        p.span_begin[t + 1] =
            p.span_begin[t] +
            static_cast<uint32_t>(thread_spans[t].size());
    }
    const uint32_t total = p.span_begin[num_threads];
    p.span_lo.resize(total);
    p.span_hi.resize(total);
    p.chunk_first_row.reserve(total + 1);
    for (int t = 0; t < num_threads; ++t) {
        for (uint32_t i = 0; i < thread_spans[t].size(); ++i) {
            const uint32_t slot = p.span_begin[t] + i;
            p.span_lo[slot] = thread_spans[t][i].first;
            p.span_hi[slot] = thread_spans[t][i].second;
            p.chunk_first_row.push_back(p.span_lo[slot]);
        }
    }
    p.chunk_first_row.push_back(rows);
    return p;
}

}  // namespace gsb
