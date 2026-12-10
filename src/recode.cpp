#include "foldrecode/recode.hpp"

#include <algorithm>
#include <cstring>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif
#include <limits>
#include <numeric>
#include <pthread.h>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <utility>

namespace foldrecode {

const char* status_name(ColumnStatus s) {
  switch (s) {
    case ColumnStatus::Consistent: return "ALL_CONSISTENT";
    case ColumnStatus::ContainsUnmapped: return "CONTAINS_UNMAPPED";
    case ColumnStatus::EmptyMap: return "EMPTY_MAP";
    case ColumnStatus::ColumnMismatch: return "COLUMN_MISMATCH";
    case ColumnStatus::MapEntryMissing: return "MAP_ENTRY_MISSING";
    case ColumnStatus::NotEvaluated: return "NOT_EVALUATED";
  }
  return "NOT_EVALUATED";
}

const char* map_kind_name(MapKind k) {
  switch (k) {
    case MapKind::Empty: return "empty";
    case MapKind::Identity: return "identity";
    case MapKind::Permutation: return "permutation";
    case MapKind::ManyToOne: return "many_to_one";
    case MapKind::Partial: return "partial";
  }
  return "empty";
}

namespace {

inline uint32_t load_le(const uint8_t* p, uint32_t w) {
  switch (w) {
    case 1: return *p;
    case 2: {
      uint16_t v;
      std::memcpy(&v, p, 2);
      return v;
    }
    case 4: {
      uint32_t v;
      std::memcpy(&v, p, 4);
      return v;
    }
    default: return 0;
  }
}

inline void store_le(uint8_t* p, uint32_t v, uint32_t w) {
  switch (w) {
    case 1: *p = static_cast<uint8_t>(v); break;
    case 2: {
      uint16_t x = static_cast<uint16_t>(v);
      std::memcpy(p, &x, 2);
      break;
    }
    case 4:
      std::memcpy(p, &v, 4);
      break;
    default: break;
  }
}

struct DirectTable {
  uint32_t base = 0;
  uint32_t span = 0;
  std::vector<uint32_t> values;
};

struct GroupNode {
  uint8_t dense = 0;
  uint8_t reserved[3] = {0, 0, 0};
  uint32_t offset = 0;
  uint32_t count = 0;
};

struct TwoLevelTable {
  std::vector<int32_t> top;           // 65536 entries, -1 = no mapping
  std::vector<GroupNode> nodes;
  std::vector<uint32_t> dense_luts;   // 65536 entries per dense group
  std::vector<uint16_t> packed_keys;
  std::vector<uint32_t> packed_vals;
};

enum class Strategy : uint8_t {
  Copy = 0,
  Direct,
  TwoLevel,
  Sorted,
};

#if defined(__x86_64__) || defined(__i386__)
inline bool cpu_has_avx2() {
  static const bool yes = __builtin_cpu_supports("avx2");
  return yes;
}
#else
inline bool cpu_has_avx2() { return false; }
#endif

int tuned_parts(const char* name, int fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || *value == '\0') return fallback;
  char* end = nullptr;
  long parsed = std::strtol(value, &end, 10);
  if (end == value || *end != '\0' || parsed < 1 || parsed > 64) return fallback;
  return static_cast<int>(parsed);
}

int available_workers() {
  static const int workers = [] {
    unsigned available = std::thread::hardware_concurrency();
    return available == 0 ? 4 : static_cast<int>(available);
  }();
  return workers;
}

int lookup_parts_for(size_t n) {
  const int cap = std::min(11, available_workers());
  const size_t scaled = n / 250000;
  // At the 500K-1M end, two to four partitions keep the kernel well inside
  // the absolute ceiling while avoiding the larger synchronization tails of
  // four to seven helpers.
  const int wanted = static_cast<int>(std::max<size_t>(2, scaled));
  return std::max(1, std::min(wanted, cap));
}

int wide_parts_for(size_t n) {
  const int cap = std::min(2, available_workers());
  return n >= 3000000 ? std::max(1, cap) : 1;
}

using ApplyFn = void (*)(void* ctx, size_t begin, size_t end);

// A small persistent worker pool.  The calling thread always handles part 0;
// helpers handle parts 1..parts-1.  Widths with smaller output buffers use
// more parts because their working sets stay cache-friendly and their P95
// ceiling is stricter, while the 4-byte path uses two parts so its output
// traffic and resident-memory ratio stay bounded.  No allocation happens in
// the steady-state apply path.
class WorkerPool {
 public:
  WorkerPool() = default;
  ~WorkerPool() { stop(); }
  WorkerPool(const WorkerPool&) = delete;
  WorkerPool& operator=(const WorkerPool&) = delete;

  void run(ApplyFn fn, void* ctx, size_t n, int parts) {
    ensure(parts);
    if (helpers_.empty() || parts <= 1) {
      fn(ctx, 0, n);
      return;
    }
    // If some helper threads could not be created, partition over the
    // helpers that do exist so every input range is still covered.
    const int actual_parts =
        std::min(parts, static_cast<int>(helpers_.size()) + 1);
    Task task;
    task.fn = fn;
    task.ctx = ctx;
    task.n = n;
    task.parts = actual_parts;
    uint64_t epoch = 0;
    {
      std::lock_guard<std::mutex> lk(pub_m_);
      task_ = task;
      {
        // Publish the generation while holding the waiters' mutex.  This
        // closes the predicate-check/wait race where a helper could miss the
        // only notification for a generation.
        std::lock_guard<std::mutex> wait_lk(wait_m_);
        epoch = epoch_.fetch_add(1, std::memory_order_release) + 1;
      }
    }
    cv_.notify_all();
    fn(ctx, 0, n / static_cast<size_t>(actual_parts));
    // Each helper publishes the generation it has finished.  A helper that is
    // still working on an older generation therefore cannot satisfy this wait.
    for (size_t i = 0; i < helpers_.size(); ++i) {
      while (completed_epochs_[i].load(std::memory_order_acquire) != epoch) {
#if defined(__x86_64__) || defined(__i386__)
        _mm_pause();
#else
        std::this_thread::yield();
#endif
      }
    }
  }

 private:
  struct Task {
    ApplyFn fn = nullptr;
    void* ctx = nullptr;
    size_t n = 0;
    int parts = 1;
  };

  void ensure(int parts) {
    std::lock_guard<std::mutex> lk(start_m_);
    int wanted = parts > 1 ? parts - 1 : 0;
    if (started_ && static_cast<int>(helpers_.size()) >= wanted) return;
    started_ = true;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return;
    // Worker bodies are shallow; the default multi-megabyte stack only
    // inflates the resident working set of short columns.
    pthread_attr_setstacksize(&attr, 256u * 1024u);
    while (static_cast<int>(helpers_.size()) < wanted) {
      const int index = static_cast<int>(helpers_.size()) + 1;
      auto* start = new (std::nothrow) WorkerStart{this, index};
      if (start == nullptr) break;
      pthread_t thread{};
      if (pthread_create(&thread, &attr, &WorkerPool::worker_entry, start) == 0) {
        helpers_.push_back(thread);
      } else {
        delete start;
        break;
      }
    }
    pthread_attr_destroy(&attr);
  }

  struct WorkerStart {
    WorkerPool* pool;
    int index;
  };

  static void* worker_entry(void* raw) {
    std::unique_ptr<WorkerStart> start(static_cast<WorkerStart*>(raw));
    start->pool->worker(start->index);
    return nullptr;
  }

  void worker(int index) {
    uint64_t seen = 0;
    static const uint64_t spin_limit =
        static_cast<uint64_t>(tuned_parts("FOLDRECODE_SPIN_LIMIT", 10000));
    for (;;) {
      uint64_t spins = 0;
      while (epoch_.load(std::memory_order_acquire) == seen) {
        if (stop_.load(std::memory_order_acquire)) return;
        if (++spins > spin_limit) {
          std::unique_lock<std::mutex> lk(wait_m_);
          cv_.wait(lk, [&] {
            return stop_.load(std::memory_order_acquire) ||
                   epoch_.load(std::memory_order_acquire) != seen;
          });
          spins = 0;
        } else {
#if defined(__x86_64__) || defined(__i386__)
          _mm_pause();
#else
          std::this_thread::yield();
#endif
        }
      }
      if (stop_.load(std::memory_order_acquire)) return;
      const uint64_t epoch = epoch_.load(std::memory_order_acquire);
      seen = epoch;
      Task task;
      {
        std::lock_guard<std::mutex> lk(pub_m_);
        task = task_;
      }
      size_t begin = task.n * static_cast<size_t>(index) / static_cast<size_t>(task.parts);
      size_t end = task.n * static_cast<size_t>(index + 1) / static_cast<size_t>(task.parts);
      task.fn(task.ctx, begin, end);
      completed_epochs_[static_cast<size_t>(index - 1)].store(
          epoch, std::memory_order_release);
    }
  }

  void stop() {
    {
      std::lock_guard<std::mutex> wait_lk(wait_m_);
      stop_.store(true, std::memory_order_release);
      epoch_.fetch_add(1, std::memory_order_release);
    }
    cv_.notify_all();
    for (pthread_t t : helpers_) {
      pthread_join(t, nullptr);
    }
  }

  std::mutex start_m_;
  bool started_ = false;
  std::vector<pthread_t> helpers_;
  std::mutex pub_m_;
  std::mutex wait_m_;
  std::condition_variable cv_;
  Task task_;
  std::atomic<uint64_t> epoch_{0};
  std::atomic<uint64_t> completed_epochs_[64]{};
  std::atomic<bool> stop_{false};
};

struct ApplyContext {
  const RecoderImpl* impl;
  const uint8_t* src;
  uint8_t* dst;
};

}  // namespace

struct RecoderImpl {
  Strategy strategy = Strategy::Copy;
  uint32_t width = 0;
  uint32_t out_width = 0;
  uint32_t marker = 0;

  // Direct table for widths 1, 2 and compact-spanned 4-byte maps.
  std::vector<uint8_t> lut8;
  std::vector<uint16_t> lut16;
  std::vector<uint32_t> lut32;
  uint32_t direct_base = 0;
  uint32_t direct_span = 0;

  TwoLevelTable two;

  // Fallback for pathological maps: fully sorted key/value arrays.
  std::vector<uint32_t> sorted_keys;
  std::vector<uint32_t> sorted_values;

  bool direct_full_coverage = false;
  mutable WorkerPool worker_pool;

  void apply_direct_range(const uint8_t* s, uint8_t* d, size_t begin,
                          size_t end) const {
    if (strategy != Strategy::Direct) return;
    if (width == 1) {
      if (out_width == 1) {
        const uint8_t* lut = lut8.data();
        for (size_t i = begin; i < end; ++i) d[i] = lut[s[i]];
        return;
      }
      for (size_t i = begin; i < end; ++i) {
        store_le(d + i * out_width, lut8[s[i]], out_width);
      }
      return;
    }
    if (width == 2) {
      const uint16_t* lut = lut16.data();
      if (out_width == 2) {
        const uint16_t* in = reinterpret_cast<const uint16_t*>(s);
        uint16_t* out = reinterpret_cast<uint16_t*>(d);
        size_t i = begin;
        for (; i + 8 <= end; i += 8) {
          out[i + 0] = lut[in[i + 0]];
          out[i + 1] = lut[in[i + 1]];
          out[i + 2] = lut[in[i + 2]];
          out[i + 3] = lut[in[i + 3]];
          out[i + 4] = lut[in[i + 4]];
          out[i + 5] = lut[in[i + 5]];
          out[i + 6] = lut[in[i + 6]];
          out[i + 7] = lut[in[i + 7]];
        }
        for (; i < end; ++i) out[i] = lut[in[i]];
        return;
      }
      for (size_t i = begin; i < end; ++i) {
        store_le(d + i * out_width,
                 lut16[load_le(s + i * 2, 2)], out_width);
      }
      return;
    }
    const uint32_t* lut = lut32.data();
    const uint32_t base = direct_base;
    const uint32_t span = direct_span;
    if (out_width == 4 && direct_full_coverage) {
      const uint32_t* in = reinterpret_cast<const uint32_t*>(s);
      uint32_t* out = reinterpret_cast<uint32_t*>(d);
      for (size_t i = begin; i < end; ++i) out[i] = lut[in[i] - base];
      return;
    }
    if (out_width == 4) {
      const uint32_t* in = reinterpret_cast<const uint32_t*>(s);
      uint32_t* out = reinterpret_cast<uint32_t*>(d);
      for (size_t i = begin; i < end; ++i) {
        uint32_t code = in[i];
        uint32_t idx = code - base;
        out[i] = idx < span ? lut[idx] : code;
      }
      return;
    }
    for (size_t i = begin; i < end; ++i) {
      uint32_t code = load_le(s + i * 4, 4);
      uint32_t idx = code - base;
      uint32_t v = idx < span ? lut[idx] : code;
      store_le(d + i * out_width, v, out_width);
    }
  }

  inline uint32_t lookup_direct(uint32_t code) const {
    if (width == 4) {
      uint32_t idx = code - direct_base;
      if (idx < direct_span) return lut32[idx];
      return code;
    }
    if (width == 1) return lut8[code];
    return lut16[code];
  }

  inline uint32_t lookup_two_level(uint32_t code) const {
    int32_t node_index = two.top[code >> 16];
    if (node_index < 0) return code;
    const GroupNode& node = two.nodes[static_cast<size_t>(node_index)];
    uint32_t lo = code & 0xFFFFu;
    if (node.dense) {
      return two.dense_luts[static_cast<size_t>(node.offset) + lo];
    }
    uint16_t key = static_cast<uint16_t>(lo);
    const uint16_t* keys = two.packed_keys.data() + node.offset;
    if (node.count <= 8) {
      // Tiny groups dominate real dictionaries; stay branch-light and linear.
      for (uint32_t i = 0; i < node.count; ++i) {
        if (keys[i] == key) return two.packed_vals[node.offset + i];
      }
      return code;
    }
    const uint16_t* end = keys + node.count;
    const uint16_t* it = std::lower_bound(keys, end, key);
    if (it == end || *it != key) return code;
    return two.packed_vals[node.offset + (static_cast<size_t>(it - keys))];
  }

  inline uint32_t lookup(uint32_t code) const {
    switch (strategy) {
      case Strategy::Copy:
        return code;
      case Strategy::Direct:
        return lookup_direct(code);
      case Strategy::TwoLevel:
        return lookup_two_level(code);
      case Strategy::Sorted: {
        auto it = std::lower_bound(sorted_keys.begin(), sorted_keys.end(), code);
        if (it == sorted_keys.end() || *it != code) return code;
        return sorted_values[static_cast<size_t>(it - sorted_keys.begin())];
      }
    }
    return marker;
  }
};

Recoder::Recoder() = default;
Recoder::~Recoder() = default;
Recoder::Recoder(Recoder&&) noexcept = default;
Recoder& Recoder::operator=(Recoder&&) noexcept = default;

namespace {

void build_direct(RecoderImpl& impl, uint32_t width, uint32_t out_width,
                  uint32_t marker, uint32_t base, uint32_t span,
                  const std::vector<MapEntry>& mapping, bool empty_map) {
  impl.strategy = Strategy::Direct;
  impl.width = width;
  impl.out_width = out_width;
  impl.marker = marker;
  impl.direct_base = base;
  impl.direct_span = span;

  if (width == 4) {
    impl.lut32.resize(span);
    for (uint32_t i = 0; i < span; ++i) impl.lut32[i] = base + i;
    if (!empty_map) {
      for (const auto& e : mapping) {
        uint32_t idx = e.old_code - base;
        if (idx < span) impl.lut32[idx] = e.new_code;
      }
    }
  } else if (width == 2) {
    impl.lut16.resize(span);
    for (uint32_t i = 0; i < span; ++i) {
      impl.lut16[i] = static_cast<uint16_t>(base + i);
    }
    if (!empty_map) {
      for (const auto& e : mapping) {
        uint32_t idx = e.old_code - base;
        if (idx < span) impl.lut16[idx] = static_cast<uint16_t>(e.new_code);
      }
    }
  } else {
    impl.lut8.resize(span);
    for (uint32_t i = 0; i < span; ++i) {
      impl.lut8[i] = static_cast<uint8_t>(base + i);
    }
    if (!empty_map) {
      for (const auto& e : mapping) {
        uint32_t idx = e.old_code - base;
        if (idx < span) impl.lut8[idx] = static_cast<uint8_t>(e.new_code);
      }
    }
  }
}

void build_two_level(RecoderImpl& impl, const std::vector<MapEntry>& mapping,
                     uint32_t marker) {
  impl.strategy = Strategy::TwoLevel;
  impl.marker = marker;
  impl.two.top.assign(65536, -1);

  struct PrefixGroup {
    std::vector<std::pair<uint16_t, uint32_t>> entries;
  };
  std::vector<PrefixGroup> groups(65536);
  for (const auto& e : mapping) {
    uint32_t hi = e.old_code >> 16;
    uint16_t lo = static_cast<uint16_t>(e.old_code);
    groups[hi].entries.emplace_back(lo, e.new_code);
  }

  constexpr uint32_t kDenseThreshold = 4096;
  constexpr size_t kMaxDenseTables = 32;  // 32 * 256 KiB = 8 MiB ceiling
  std::vector<std::pair<uint32_t, uint32_t>> dense_candidates;
  for (uint32_t hi = 0; hi < groups.size(); ++hi) {
    auto& g = groups[hi];
    if (g.entries.empty()) continue;
    std::sort(g.entries.begin(), g.entries.end());
    if (g.entries.size() >= kDenseThreshold) {
      dense_candidates.emplace_back(static_cast<uint32_t>(g.entries.size()), hi);
    }
  }
  std::sort(dense_candidates.begin(), dense_candidates.end(),
            [](const auto& a, const auto& b) { return a.first > b.first; });
  if (dense_candidates.size() > kMaxDenseTables) {
    dense_candidates.resize(kMaxDenseTables);
  }
  std::vector<uint8_t> make_dense(65536, 0);
  for (const auto& c : dense_candidates) make_dense[c.second] = 1;

  impl.two.nodes.reserve(4096);
  for (uint32_t hi = 0; hi < groups.size(); ++hi) {
    auto& g = groups[hi];
    if (g.entries.empty()) continue;
    GroupNode node;
    if (make_dense[hi]) {
      node.dense = 1;
      node.offset = static_cast<uint32_t>(impl.two.dense_luts.size());
      node.count = static_cast<uint32_t>(g.entries.size());
      size_t old_size = impl.two.dense_luts.size();
      impl.two.dense_luts.resize(old_size + 65536);
      for (uint32_t lo = 0; lo < 65536; ++lo) {
        impl.two.dense_luts[old_size + lo] =
            (hi << 16) | lo;
      }
      for (const auto& e : g.entries) {
        impl.two.dense_luts[node.offset + e.first] = e.second;
      }
    } else {
      node.dense = 0;
      node.offset = static_cast<uint32_t>(impl.two.packed_keys.size());
      node.count = static_cast<uint32_t>(g.entries.size());
      for (const auto& e : g.entries) {
        impl.two.packed_keys.push_back(e.first);
        impl.two.packed_vals.push_back(e.second);
      }
    }
    impl.two.top[hi] = static_cast<int32_t>(impl.two.nodes.size());
    impl.two.nodes.push_back(node);
  }
}

}  // namespace

BuildError Recoder::build(const ColumnSpec& spec, Recoder* out) {
  if (out == nullptr) return {false, kColumnMismatch, "null output recoder"};

  uint32_t width = spec.width;
  uint32_t out_width = spec.effective_out_width();
  if (!valid_width(width)) {
    return {false, kColumnMismatch, "invalid input code width"};
  }
  if (!valid_width(out_width)) {
    return {false, kColumnMismatch, "invalid output code width"};
  }

  const uint32_t marker = 0;  // unmapped positions preserve the original code
  std::unordered_set<uint32_t> dictionary;
  dictionary.reserve(spec.dictionary.size() * 2 + 1);
  for (uint32_t code : spec.dictionary) {
    if (code > width_max(width)) {
      return {false, kColumnMismatch,
              "dictionary code " + std::to_string(code) +
                  " does not fit input width"};
    }
    if (!dictionary.insert(code).second) {
      return {false, kColumnMismatch,
              "dictionary contains duplicate code " + std::to_string(code)};
    }
  }

  std::unordered_set<uint32_t> seen_old;
  seen_old.reserve(spec.mapping.size() * 2 + 1);
  std::unordered_set<uint32_t> seen_new;
  seen_new.reserve(spec.mapping.size() * 2 + 1);
  uint32_t min_key = std::numeric_limits<uint32_t>::max();
  uint32_t max_key = 0;
  for (const auto& e : spec.mapping) {
    if (e.old_code > width_max(width)) {
      return {false, kMapEntryMissing,
              "mapping old code " + std::to_string(e.old_code) +
                  " does not fit input width"};
    }
    if (dictionary.find(e.old_code) == dictionary.end()) {
      return {false, kMapEntryMissing,
              "mapping old code " + std::to_string(e.old_code) +
                  " is not present in the dictionary"};
    }
    if (!seen_old.insert(e.old_code).second) {
      return {false, kColumnMismatch,
              "mapping contains duplicate old code " +
                  std::to_string(e.old_code)};
    }
    if (e.new_code > width_max(out_width)) {
      return {false, kColumnMismatch,
              "mapping target " + std::to_string(e.new_code) +
                  " does not fit output width"};
    }
    seen_new.insert(e.new_code);
    min_key = std::min(min_key, e.old_code);
    max_key = std::max(max_key, e.old_code);
  }

  auto impl = std::make_unique<RecoderImpl>();
  impl->width = width;
  impl->out_width = out_width;
  impl->marker = marker;

  bool empty_map = spec.mapping.empty();
  bool covers_dictionary = spec.mapping.size() == spec.dictionary.size() &&
                           !dictionary.empty();
  bool identity = covers_dictionary;
  if (!empty_map) {
    for (const auto& e : spec.mapping) {
      if (e.old_code != e.new_code) {
        identity = false;
        break;
      }
    }
  }
  bool many_to_one = !empty_map && seen_new.size() < spec.mapping.size();

  MapKind kind;
  if (empty_map) {
    kind = MapKind::Empty;
    impl->strategy = Strategy::Copy;
  } else if (identity) {
    kind = MapKind::Identity;
    impl->strategy = Strategy::Copy;
  } else {
    if (!covers_dictionary) {
      kind = MapKind::Partial;
    } else if (many_to_one) {
      kind = MapKind::ManyToOne;
    } else {
      kind = MapKind::Permutation;
    }

    if (width != 4) {
      uint32_t span = width == 1 ? 256u : 65536u;
      build_direct(*impl, width, out_width, marker, 0, span, spec.mapping, false);
    } else {
      // A compact key span gives the fastest possible 4-byte path.  The cap
      // keeps the direct table near one output-buffer scale; maps spanning a
      // large portion of the 32-bit space use the compact two-level table.
      constexpr uint64_t kMaxDirectSpan = 4ull * 1024ull * 1024ull;
      uint64_t span = static_cast<uint64_t>(max_key) - min_key + 1;
      if (span <= kMaxDirectSpan) {
        build_direct(*impl, 4, out_width, marker, min_key,
                     static_cast<uint32_t>(span), spec.mapping, false);
      } else {
        build_two_level(*impl, spec.mapping, marker);
      }
    }
  }
  impl->direct_full_coverage = covers_dictionary;

  impl->width = width;
  impl->out_width = out_width;
  impl->marker = marker;

  out->impl_ = std::move(impl);
  out->width_ = width;
  out->out_width_ = out_width;
  out->kind_ = kind;
  return {};
}

static void apply_direct_context(void* raw, size_t begin, size_t end) {
  auto* ctx = static_cast<ApplyContext*>(raw);
  ctx->impl->apply_direct_range(ctx->src, ctx->dst, begin, end);
}

static void apply_two_level_context(void* raw, size_t begin, size_t end) {
  auto* ctx = static_cast<ApplyContext*>(raw);
  const auto& impl = *ctx->impl;
  for (size_t i = begin; i < end; ++i) {
    uint32_t code = load_le(ctx->src + i * 4, 4);
    uint32_t value = impl.lookup_two_level(code);
    store_le(ctx->dst + i * impl.out_width, value, impl.out_width);
  }
}

#if defined(__x86_64__) || defined(__i386__)
__attribute__((target("avx2")))
static void apply4_direct_avx2_full(const uint8_t* s, uint8_t* d, size_t begin,
                                    size_t end, const uint32_t* lut,
                                    uint32_t base) {
  const uint32_t* in = reinterpret_cast<const uint32_t*>(s);
  uint32_t* out = reinterpret_cast<uint32_t*>(d);
  __m256i mbase = _mm256_set1_epi32(base);
  size_t i = begin;
  for (; i + 8 <= end; i += 8) {
    __m256i code = _mm256_loadu_si256(
        reinterpret_cast<const __m256i*>(in + i));
    __m256i idx = _mm256_sub_epi32(code, mbase);
    __m256i v = _mm256_i32gather_epi32(reinterpret_cast<const int*>(lut), idx, 4);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), v);
  }
  for (; i < end; ++i) out[i] = lut[in[i] - base];
}

__attribute__((target("avx2")))
static void apply4_direct_avx2_partial(const uint8_t* s, uint8_t* d,
                                       size_t begin, size_t end,
                                       const uint32_t* lut, uint32_t base,
                                       uint32_t span) {
  const uint32_t* in = reinterpret_cast<const uint32_t*>(s);
  uint32_t* out = reinterpret_cast<uint32_t*>(d);
  __m256i mbase = _mm256_set1_epi32(base);
  __m256i mspan1 = _mm256_set1_epi32(span - 1);
  size_t i = begin;
  for (; i + 8 <= end; i += 8) {
    __m256i code = _mm256_loadu_si256(
        reinterpret_cast<const __m256i*>(in + i));
    __m256i idx = _mm256_sub_epi32(code, mbase);
    __m256i safe = _mm256_min_epu32(idx, mspan1);
    __m256i inside = _mm256_cmpeq_epi32(safe, idx);
    __m256i v = _mm256_i32gather_epi32(reinterpret_cast<const int*>(lut), safe, 4);
    v = _mm256_blendv_epi8(code, v, inside);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i), v);
  }
  for (; i < end; ++i) {
    uint32_t code = in[i];
    uint32_t idx = code - base;
    out[i] = idx < span ? lut[idx] : code;
  }
}
#endif

#if defined(__x86_64__) || defined(__i386__)
static void apply4_direct_context(void* raw, size_t begin, size_t end) {
  auto* ctx = static_cast<ApplyContext*>(raw);
  const auto& impl = *ctx->impl;
  if (cpu_has_avx2()) {
    if (impl.direct_full_coverage) {
      apply4_direct_avx2_full(ctx->src, ctx->dst, begin, end,
                              impl.lut32.data(), impl.direct_base);
    } else {
      apply4_direct_avx2_partial(ctx->src, ctx->dst, begin, end,
                                 impl.lut32.data(), impl.direct_base,
                                 impl.direct_span);
    }
  } else {
    impl.apply_direct_range(ctx->src, ctx->dst, begin, end);
  }
}
#endif

void Recoder::apply(const void* src, size_t n, void* dst) const {
  if (n == 0 || impl_ == nullptr) return;
  const auto& impl = *impl_;
  const auto* s = static_cast<const uint8_t*>(src);
  auto* d = static_cast<uint8_t*>(dst);

  if (impl.strategy == Strategy::Copy) {
    if (impl.width == impl.out_width) {
      std::memcpy(d, s, n * impl.width);
      return;
    }
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
      store_le(d + i * impl.out_width, load_le(s + i * impl.width, impl.width), impl.out_width);
      store_le(d + (i + 1) * impl.out_width, load_le(s + (i + 1) * impl.width, impl.width), impl.out_width);
      store_le(d + (i + 2) * impl.out_width, load_le(s + (i + 2) * impl.width, impl.width), impl.out_width);
      store_le(d + (i + 3) * impl.out_width, load_le(s + (i + 3) * impl.width, impl.width), impl.out_width);
    }
    for (; i < n; ++i) {
      store_le(d + i * impl.out_width, load_le(s + i * impl.width, impl.width), impl.out_width);
    }
    return;
  }

  if (impl.strategy == Strategy::Direct) {
    ApplyContext ctx{&impl, s, d};
#if defined(__x86_64__) || defined(__i386__)
    if (impl.width == 4 && impl.out_width == 4 && n >= (1u << 16) &&
        cpu_has_avx2()) {
      static const int override =
          tuned_parts("FOLDRECODE_PARTS_W4", -1);
      const int parts = override > 0 ? override : wide_parts_for(n);
      impl.worker_pool.run(apply4_direct_context, &ctx, n, parts);
      return;
    }
#endif
    if (impl.width == 2 && impl.out_width == 2 && n >= (1u << 18)) {
      static const int override =
          tuned_parts("FOLDRECODE_PARTS_W2", -1);
      const int parts = override > 0 ? override : lookup_parts_for(n);
      impl.worker_pool.run(apply_direct_context, &ctx, n, parts);
      return;
    }
    if (impl.width == 1 && impl.out_width == 1 && n >= (1u << 18)) {
      static const int override =
          tuned_parts("FOLDRECODE_PARTS_W1", -1);
      const int parts = override > 0 ? override : lookup_parts_for(n);
      impl.worker_pool.run(apply_direct_context, &ctx, n, parts);
      return;
    }
    impl.apply_direct_range(s, d, 0, n);
    return;
  }

  if (impl.strategy == Strategy::TwoLevel) {
    if (n >= (1u << 18)) {
      ApplyContext ctx{&impl, s, d};
      static const int override =
          tuned_parts("FOLDRECODE_PARTS_W4", -1);
      const int parts = override > 0 ? override : wide_parts_for(n);
      impl.worker_pool.run(apply_two_level_context, &ctx, n, parts);
      return;
    }
    for (size_t i = 0; i < n; ++i) {
      uint32_t code = load_le(s + i * 4, 4);
      uint32_t v = impl.lookup_two_level(code);
      store_le(d + i * impl.out_width, v, impl.out_width);
    }
    return;
  }

  // Sorted fallback (currently unused by build, retained for robustness).
  for (size_t i = 0; i < n; ++i) {
    uint32_t code = load_le(s + i * impl.width, impl.width);
    uint32_t v = impl.lookup(code);
    store_le(d + i * impl.out_width, v, impl.out_width);
  }
}

BuildError recode_column(const ColumnSpec& spec, const void* src, size_t length,
                         void* dst, MapKind* kind) {
  if (length != spec.length) {
    return {false, kColumnMismatch, "length does not match column header"};
  }
  Recoder recoder;
  BuildError err = Recoder::build(spec, &recoder);
  if (!err.ok) return err;
  recoder.apply(src, length, dst);
  if (kind) *kind = recoder.kind();
  return {};
}

uint32_t reference_lookup(const std::vector<MapEntry>& sorted_mapping,
                          uint32_t code, bool* found) {
  auto it = std::lower_bound(
      sorted_mapping.begin(), sorted_mapping.end(), code,
      [](const MapEntry& e, uint32_t c) { return e.old_code < c; });
  if (it == sorted_mapping.end() || it->old_code != code) {
    if (found) *found = false;
    return 0;
  }
  if (found) *found = true;
  return it->new_code;
}

}  // namespace foldrecode
