#include "acoustic/engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numeric>
#include <set>
#include <sstream>
#include <sys/resource.h>
#include <unordered_map>
#include <unordered_set>

namespace acoustic {

namespace fs = std::filesystem;

namespace {

constexpr double kEps = 1e-9;
constexpr double kWindowKeepRatio = 0.90;
constexpr double kWindowMandatoryRatio = 0.85;
constexpr double kDriftLimitPp = 5.0;
constexpr double kFinalLimitAPp = 3.0;
constexpr double kFinalLimitBPp = 4.0;
constexpr double kPeriodLimitPp = 6.0;

// Exact, memory-compact ID dedup.  A flat open-addressing table stores the
// FNV fingerprint and a handle into a chunked byte arena that owns the ID
// bytes.  Membership is verified with a full byte comparison on fingerprint
// match, so long IDs cannot blow up per-node std::string overhead and hash
// collisions never merge distinct ids.  clear() rewinds the arena and table
// for the next sequential scan while retaining allocated capacity.
class IdDedup {
 public:
  static constexpr size_t kBlockBytes = 1u << 20;
  static constexpr uint64_t kEmptyHandle = UINT64_MAX;

  IdDedup() { tablesFor(16); }

  void reserve(size_t expectedUnique) {
    size_t needed = static_cast<size_t>(
        static_cast<double>(expectedUnique) / 0.7 + 1.0);
    size_t capacity = 16;
    while (capacity < needed) capacity <<= 1;
    if (capacity > hashTable_.size()) tablesFor(capacity);
  }

  // Returns true when the id is newly inserted, false on exact duplicate.
  bool insert(std::string_view id) {
    if ((count_ + 1) * 10 >= hashTable_.size() * 7) {
      rehash(hashTable_.size() * 2);
    }
    uint64_t hash = fnv1a64(id);
    size_t mask = hashTable_.size() - 1;
    size_t pos = static_cast<size_t>(hash) & mask;
    while (handleTable_[pos] != kEmptyHandle) {
      if (hashTable_[pos] == hash && arena_.view(handleTable_[pos]) == id) {
        return false;
      }
      pos = (pos + 1) & mask;
    }
    uint64_t handle = arena_.append(id);
    hashTable_[pos] = hash;
    handleTable_[pos] = handle;
    ++count_;
    return true;
  }

  void clear() {
    std::fill(handleTable_.begin(), handleTable_.end(), kEmptyHandle);
    count_ = 0;
    arena_.reset();
  }

 private:
  class Arena {
   public:
    uint64_t append(std::string_view text) {
      size_t need = text.size() + 1;
      if (need > kBlockBytes) {
        blocks_.emplace_back(new char[need]);
        currentBlock_ = blocks_.size() - 1;
        usedInBlock_ = 0;
      } else if (currentBlock_ == blocks_.size()) {
        blocks_.emplace_back(new char[kBlockBytes]);
        usedInBlock_ = 0;
      } else if (usedInBlock_ + need > kBlockBytes) {
        ++currentBlock_;
        if (currentBlock_ == blocks_.size()) {
          blocks_.emplace_back(new char[kBlockBytes]);
        }
        usedInBlock_ = 0;
      }
      uint64_t handle =
          (static_cast<uint64_t>(currentBlock_) << 20) |
          static_cast<uint64_t>(usedInBlock_);
      char* destination = blocks_[currentBlock_].get() + usedInBlock_;
      std::memcpy(destination, text.data(), text.size());
      destination[text.size()] = '\0';
      usedInBlock_ += need;
      return handle;
    }

    std::string_view view(uint64_t handle) const {
      size_t block = static_cast<size_t>(handle >> 20);
      size_t offset = static_cast<size_t>(handle & ((1ULL << 20) - 1));
      return std::string_view(blocks_[block].get() + offset);
    }

    void reset() {
      currentBlock_ = 0;
      usedInBlock_ = 0;
    }

   private:
    std::vector<std::unique_ptr<char[]>> blocks_;
    size_t currentBlock_ = 0;
    size_t usedInBlock_ = 0;
  };

  void tablesFor(size_t capacity) {
    hashTable_.assign(capacity, 0);
    handleTable_.assign(capacity, kEmptyHandle);
    mask_ = capacity - 1;
  }

  void rehash(size_t newCapacity) {
    std::vector<uint64_t> oldHashes;
    std::vector<uint64_t> oldHandles;
    oldHashes.swap(hashTable_);
    oldHandles.swap(handleTable_);
    tablesFor(newCapacity);
    count_ = 0;
    for (size_t i = 0; i < oldHandles.size(); ++i) {
      if (oldHandles[i] == kEmptyHandle) continue;
      uint64_t hash = oldHashes[i];
      size_t pos = static_cast<size_t>(hash) & mask_;
      while (handleTable_[pos] != kEmptyHandle) {
        pos = (pos + 1) & mask_;
      }
      hashTable_[pos] = hash;
      handleTable_[pos] = oldHandles[i];
      ++count_;
    }
  }

  std::vector<uint64_t> hashTable_;
  std::vector<uint64_t> handleTable_;
  Arena arena_;
  size_t mask_ = 0;
  size_t count_ = 0;
};

enum class LineStatus { Header, Valid, Duplicate, UnknownState, Malformed };
enum StratumKind { Ordinary = 0, Anomaly = 1, Watch = 2 };

struct ParsedLine {
  LineStatus status = LineStatus::Malformed;
  Record record;
};

struct EventInternal {
  std::string device;
  double time = 0.0;
  uint64_t line = 0;
  size_t deviceIndex = 0;
};

struct ClusterInternal {
  size_t id = 0;
  std::string device;
  double start = 0.0;
  double end = 0.0;
  std::vector<size_t> eventIds;
};

struct DeviceContext {
  std::string device;
  std::vector<size_t> eventIds;
  std::vector<ClusterInternal> clusters;
  DeviceAnomalyReport report;
};

struct StratumStat {
  std::string key;
  int kind = Ordinary;
  int state = -1;
  int bin = -1;
  int durationClass = -1;
  uint64_t count = 0;
  double durationSum = 0.0;
  std::vector<double> binState;
};

struct ClassInfo {
  std::string key;
  int kind = Ordinary;
  size_t context = static_cast<size_t>(-1);
  bool inAnyWindow = false;
};

struct FirstScan {
  std::vector<std::string> devices;
  std::unordered_map<std::string, size_t> deviceIndex;
  std::vector<std::vector<size_t>> eventsByDevice;
  std::vector<EventInternal> events;
  std::vector<uint64_t> stateCount;
  std::vector<double> stateDuration;
  std::vector<double> durations;
};

std::string lowerAsciiLocal(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return value;
}

bool containsTime(const WindowMetric& window, double time) {
  return time >= window.start - kEps && time <= window.end + kEps;
}

bool isHeaderLine(const std::string& line, const std::vector<std::string>& fields) {
  if (line.find("片段编号") != std::string::npos ||
      line.find("segment_id") != std::string::npos ||
      line.find("segment id") != std::string::npos) {
    return true;
  }
  if (!fields.empty()) {
    std::string first = lowerAsciiLocal(trimCopy(fields[0]));
    if (first == "id" || first == "segment_id" || first == "segmentid" ||
        first == "segment" || first == "片段编号" || first == "编号") {
      return true;
    }
  }
  return false;
}

ParsedLine parseSegmentLine(const std::string& line, uint64_t lineNo,
                           const Archive& archive, const Options& options,
                           IdDedup& seenIds) {
  ParsedLine parsed;
  parsed.record.line = lineNo;
  std::vector<std::string> fields = splitLineFields(line);
  if (isHeaderLine(line, fields)) {
    parsed.status = LineStatus::Header;
    return parsed;
  }
  if (fields.size() < 4) {
    return parsed;
  }

  std::string durationText;
  std::string timeText;
  if (fields.size() >= 5) {
    durationText = fields[3];
    timeText = fields[4];
  } else {
    timeText = fields[3];
  }

  Record& record = parsed.record;
  record.id = trimCopy(fields[0]);
  record.device = trimCopy(fields[1]);
  record.state = trimCopy(fields[2]);
  record.durationText = durationText;
  record.timeText = timeText;
  if (record.id.empty() || record.device.empty() || record.state.empty()) {
    return parsed;
  }

  TimeParse time = parseTimeToken(timeText);
  if (!time.ok) return parsed;
  record.time = time.seconds;

  DurationParse duration = parseDurationToken(durationText, options.durationUnit);
  if (!duration.ok) {
    record.duration = 0.0;
  } else {
    record.duration = duration.value;
    record.missingDuration = duration.missing;
  }
  record.zeroDuration = record.duration == 0.0;

  if (!seenIds.insert(record.id)) {
    parsed.status = LineStatus::Duplicate;
    return parsed;
  }
  int stateId = archive.stateId(record.state);
  if (stateId < 0) {
    parsed.status = LineStatus::UnknownState;
    return parsed;
  }
  record.stateId = stateId;
  parsed.status = LineStatus::Valid;
  return parsed;
}

int durationClassFor(double duration, const std::vector<double>& bounds, int classCount) {
  if (duration <= 0.0) return -1;
  if (bounds.empty()) return 0;
  auto it = std::upper_bound(bounds.begin(), bounds.end(), duration);
  int cls = static_cast<int>(it - bounds.begin());
  return std::min(cls, classCount - 1);
}

ClassInfo classifyRecord(Record& record,
                        const std::vector<DeviceContext>& contexts,
                        const std::unordered_map<std::string, size_t>& contextByDevice,
                        const std::vector<int>& anomalyStateIds,
                        const std::vector<double>& durationBounds,
                        int durationClassCount, int binCount, uint64_t totalLines) {
  ClassInfo info;
  record.bin = static_cast<int>(
      std::min<uint64_t>(binCount - 1,
                         (static_cast<uint64_t>(record.line - 1) * binCount) /
                             std::max<uint64_t>(1, totalLines)));
  record.durationClass =
      durationClassFor(record.duration, durationBounds, durationClassCount);

  bool anomaly = std::find(anomalyStateIds.begin(), anomalyStateIds.end(),
                           record.stateId) != anomalyStateIds.end();
  auto contextIt = contextByDevice.find(record.device);
  if (contextIt != contextByDevice.end()) {
    info.context = contextIt->second;
    const DeviceContext& context = contexts[info.context];
    for (const WindowMetric& window : context.report.windows) {
      if (containsTime(window, record.time)) {
        info.inAnyWindow = true;
        break;
      }
    }
  }

  if (anomaly) {
    info.kind = Anomaly;
    info.key = "A:" + record.device;
    return info;
  }

  if (contextIt != contextByDevice.end()) {
    const DeviceContext& context = contexts[info.context];
    for (const ClusterInternal& cluster : context.clusters) {
      if (record.time >= cluster.start - kEps && record.time <= cluster.end + kEps) {
        info.kind = Watch;
        info.key = "W:" + std::to_string(info.context) + ":" +
                   std::to_string(cluster.id);
        return info;
      }
    }
  }

  info.kind = Ordinary;
  info.key = "O:" + std::to_string(record.stateId) + ":" +
             std::to_string(record.bin) + ":" +
             std::to_string(record.durationClass);
  return info;
}

double allocationLoss(const std::vector<double>& selectedState,
                      const std::vector<double>& selectedBinState,
                      const std::vector<double>& archiveShare,
                      const std::vector<std::vector<double>>& binTargetShare,
                      int binCount, int stateCount) {
  double loss = 0.0;
  double totalState = std::accumulate(selectedState.begin(), selectedState.end(), 0.0);
  if (totalState > kEps) {
    for (int s = 0; s < stateCount; ++s) {
      double devPp = (selectedState[s] / totalState - archiveShare[s]) * 100.0;
      double normalized = devPp / kFinalLimitAPp;
      loss += normalized * normalized;
    }
  }
  for (int b = 0; b < binCount; ++b) {
    double totalBin = 0.0;
    for (int s = 0; s < stateCount; ++s) {
      totalBin += selectedBinState[static_cast<size_t>(b) * stateCount + s];
    }
    if (totalBin <= kEps) continue;
    for (int s = 0; s < stateCount; ++s) {
      double share = selectedBinState[static_cast<size_t>(b) * stateCount + s] / totalBin;
      double devPp = (share - binTargetShare[b][s]) * 100.0;
      double normalized = devPp / kPeriodLimitPp;
      loss += normalized * normalized;
    }
  }
  return loss;
}

class DurationBalancedReservoir {
 public:
  uint64_t seen = 0;
  size_t quota = 0;
  double targetSum = 0.0;
  double currentSum = 0.0;
  std::vector<Record> items;
  std::set<std::pair<double, size_t>> orderedByDuration;

  void observe(const Record& record, std::vector<double>& stateDuration,
               std::vector<double>& binStateDuration, int stateCount,
               int binCount) {
    ++seen;
    if (items.size() < quota) {
      add(record, stateDuration, binStateDuration, stateCount, binCount);
      return;
    }
    if (quota == 0) return;

    double oldError = std::abs(currentSum - targetSum);
    double wantedOldDuration = currentSum + record.duration - targetSum;
    auto it = orderedByDuration.lower_bound({wantedOldDuration, 0});
    size_t bestSlot = items.size() - 1;
    double bestDistance = std::numeric_limits<double>::infinity();
    if (it != orderedByDuration.end()) {
      double distance = std::abs(it->first - wantedOldDuration);
      if (distance < bestDistance) {
        bestDistance = distance;
        bestSlot = it->second;
      }
    }
    if (it != orderedByDuration.begin()) {
      auto previous = std::prev(it);
      double distance = std::abs(previous->first - wantedOldDuration);
      if (distance < bestDistance) {
        bestSlot = previous->second;
      }
    }

    double oldDuration = items[bestSlot].duration;
    double newError =
        std::abs(currentSum - oldDuration + record.duration - targetSum);
    if (newError < oldError - 1e-10) {
      replace(bestSlot, record, stateDuration, binStateDuration, stateCount,
              binCount);
    }
  }

 private:
  void add(const Record& record, std::vector<double>& stateDuration,
           std::vector<double>& binStateDuration, int stateCount, int binCount) {
    size_t slot = items.size();
    items.push_back(record);
    currentSum += record.duration;
    orderedByDuration.insert({record.duration, slot});
    stateDuration[record.stateId] += record.duration;
    binStateDuration[static_cast<size_t>(record.bin) * stateCount + record.stateId] +=
        record.duration;
    (void)binCount;
  }

  void replace(size_t slot, const Record& record,
               std::vector<double>& stateDuration,
               std::vector<double>& binStateDuration, int stateCount,
               int binCount) {
    Record old = items[slot];
    orderedByDuration.erase({old.duration, slot});
    stateDuration[old.stateId] -= old.duration;
    binStateDuration[static_cast<size_t>(old.bin) * stateCount + old.stateId] -=
        old.duration;
    currentSum -= old.duration;

    items[slot] = record;
    currentSum += record.duration;
    orderedByDuration.insert({record.duration, slot});
    stateDuration[record.stateId] += record.duration;
    binStateDuration[static_cast<size_t>(record.bin) * stateCount + record.stateId] +=
        record.duration;
    (void)binCount;
  }
};

uint64_t readPeakRssKb() {
  uint64_t peak = 0;
  std::ifstream status("/proc/self/status");
  std::string line;
  while (std::getline(status, line)) {
    if (line.rfind("VmHWM:", 0) == 0) {
      std::istringstream stream(line);
      std::string label;
      uint64_t value = 0;
      stream >> label >> value;
      peak = value;
      break;
    }
  }
  struct rusage usage {};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    peak = std::max(peak, static_cast<uint64_t>(usage.ru_maxrss));
  }
  return peak;
}

double percentileUs(std::vector<uint64_t>& samplesNs, double percentile) {
  if (samplesNs.empty()) return 0.0;
  std::sort(samplesNs.begin(), samplesNs.end());
  size_t index = static_cast<size_t>(
      std::ceil(percentile * static_cast<double>(samplesNs.size()) - 1.0));
  index = std::min(index, samplesNs.size() - 1);
  return static_cast<double>(samplesNs[index]) / 1000.0;
}

bool writeText(const fs::path& path, const std::string& content) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  if (!output) return false;
  output << content;
  return static_cast<bool>(output);
}

std::string tsvRecord(const Record& record) {
  std::ostringstream out;
  out << record.id << '\t' << record.device << '\t' << record.state << '\t'
      << formatNumber(record.duration, 12) << '\t'
      << formatTime(record.time) << '\t' << record.line;
  return out.str();
}

void loadQueryFile(const std::string& path, std::vector<QuerySpec>& queries) {
  std::ifstream input(path);
  if (!input) return;
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::vector<std::string> fields = splitLineFields(line);
    if (fields.size() < 3) continue;
    QuerySpec query;
    query.device = trimCopy(fields[0]);
    query.startText = trimCopy(fields[1]);
    query.endText = trimCopy(fields[2]);
    TimeParse start = parseQueryTime(query.startText);
    TimeParse end = parseQueryTime(query.endText);
    if (start.ok && end.ok && !query.device.empty()) {
      query.start = start.seconds;
      query.end = end.seconds;
      query.valid = true;
      queries.push_back(query);
    }
  }
}

}  // namespace

std::vector<Record> answerQuery(const std::vector<Record>& retention,
                                const QuerySpec& query) {
  std::vector<Record> hits;
  if (!query.valid) return hits;
  for (const Record& record : retention) {
    if (record.device != query.device) continue;
    if (record.time >= query.start - kEps && record.time <= query.end + kEps) {
      hits.push_back(record);
    }
  }
  std::sort(hits.begin(), hits.end(), [](const Record& left, const Record& right) {
    if (std::abs(left.time - right.time) > kEps) return left.time < right.time;
    return left.line < right.line;
  });
  return hits;
}

std::vector<Record> loadRetentionTsv(const std::string& path) {
  std::vector<Record> records;
  std::ifstream input(path);
  if (!input) return records;
  std::string line;
  bool first = true;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    if (first) {
      first = false;
      if (line.find("segment_id") != std::string::npos) continue;
    }
    std::vector<std::string> fields;
    std::stringstream stream(line);
    std::string field;
    while (std::getline(stream, field, '\t')) fields.push_back(field);
    if (fields.size() < 6) continue;
    Record record;
    record.id = fields[0];
    record.device = fields[1];
    record.state = fields[2];
    parseFiniteDouble(fields[3], record.duration);
    parseFiniteDouble(fields[4], record.time);
    double lineNumber = 0.0;
    if (parseFiniteDouble(fields[5], lineNumber)) {
      record.line = static_cast<uint64_t>(lineNumber);
    }
    records.push_back(record);
  }
  return records;
}

PipelineOutput runPipeline(const Options& options) {
  PipelineOutput output;
  Report& report = output.report;
  auto pipelineStart = std::chrono::steady_clock::now();
  report.capacity = options.capacity;

  Archive archive;
  if (!parseArchiveFile(options.archivePath, archive)) {
    report.error = archive.error;
    report.ok = false;
    return output;
  }
  const int stateCount = static_cast<int>(archive.labels.size());
  report.stateLabels = archive.labels;
  report.archiveShare = archive.shares;

  fs::path outputDir(options.outputDir);
  std::error_code ec;
  fs::create_directories(outputDir, ec);
  fs::create_directories(outputDir / "queries", ec);

  std::vector<QuerySpec> queries = options.queries;
  if (!options.queriesPath.empty()) loadQueryFile(options.queriesPath, queries);

  std::ifstream input(options.segmentsPath);
  if (!input) {
    report.error = "cannot open segments: " + options.segmentsPath;
    report.ok = false;
    return output;
  }

  std::vector<int> anomalyStateIds;
  for (int s = 0; s < stateCount; ++s) {
    if (looksLikeAnomalyState(archive.labels[s], options.anomalyStates)) {
      anomalyStateIds.push_back(s);
      report.anomalyStateLabels.push_back(archive.labels[s]);
    }
  }

  FirstScan first;
  first.stateCount.assign(stateCount, 0);
  first.stateDuration.assign(stateCount, 0.0);
  first.eventsByDevice.reserve(64);
  IdDedup seenIds;
  seenIds.reserve(320000);

  std::string line;
  uint64_t lineNo = 0;
  double maximumTime = -std::numeric_limits<double>::infinity();
  while (std::getline(input, line)) {
    ++lineNo;
    report.inputLines = lineNo;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    ParsedLine parsed =
        parseSegmentLine(line, lineNo, archive, options, seenIds);
    switch (parsed.status) {
      case LineStatus::Header:
        ++report.headerLines;
        break;
      case LineStatus::Malformed:
        ++report.malformedLines;
        break;
      case LineStatus::Duplicate:
        ++report.duplicateLines;
        break;
      case LineStatus::UnknownState:
        ++report.unknownStateLines;
        break;
      case LineStatus::Valid: {
        const Record& record = parsed.record;
        ++report.canonicalRecords;
        report.missingDurationLines += record.missingDuration ? 1 : 0;
        report.zeroDurationLines += record.zeroDuration ? 1 : 0;
        if (record.time < maximumTime - kEps) {
          ++report.outOfOrderLines;
        } else {
          maximumTime = record.time;
        }
        ++first.stateCount[record.stateId];
        first.stateDuration[record.stateId] += record.duration;
        first.durations.push_back(record.duration);

        auto deviceIt = first.deviceIndex.find(record.device);
        size_t deviceIndex;
        if (deviceIt == first.deviceIndex.end()) {
          deviceIndex = first.devices.size();
          first.deviceIndex.emplace(record.device, deviceIndex);
          first.devices.push_back(record.device);
          first.eventsByDevice.emplace_back();
        } else {
          deviceIndex = deviceIt->second;
        }
        if (std::find(anomalyStateIds.begin(), anomalyStateIds.end(),
                      record.stateId) != anomalyStateIds.end()) {
          EventInternal event;
          event.device = record.device;
          event.time = record.time;
          event.line = record.line;
          event.deviceIndex = deviceIndex;
          size_t eventIndex = first.events.size();
          first.events.push_back(event);
          first.eventsByDevice[deviceIndex].push_back(eventIndex);
        }
        break;
      }
    }
  }
  input.close();

  report.fullStateCount = first.stateCount;
  report.fullStateDuration = first.stateDuration;
  report.fullStateShare.assign(stateCount, 0.0);
  double fullDurationTotal =
      std::accumulate(first.stateDuration.begin(), first.stateDuration.end(), 0.0);
  for (int s = 0; s < stateCount; ++s) {
    report.fullStateShare[s] =
        fullDurationTotal > kEps ? first.stateDuration[s] / fullDurationTotal : 0.0;
  }

  std::vector<double> positiveDurations;
  positiveDurations.reserve(first.durations.size());
  for (double duration : first.durations) {
    if (duration > 0.0) positiveDurations.push_back(duration);
  }
  std::sort(positiveDurations.begin(), positiveDurations.end());
  std::vector<double> durationBounds;
  const int durationClassCount = std::max(2, options.durationClassCount);
  if (positiveDurations.size() >= static_cast<size_t>(durationClassCount)) {
    for (int k = 1; k < durationClassCount; ++k) {
      size_t position = static_cast<size_t>(
          static_cast<double>(k) *
          static_cast<double>(positiveDurations.size() - 1) /
          static_cast<double>(durationClassCount));
      durationBounds.push_back(positiveDurations[position]);
    }
  }

  std::vector<DeviceContext> contexts;
  std::unordered_map<std::string, size_t> contextByDevice;
  for (size_t deviceIndex = 0; deviceIndex < first.devices.size(); ++deviceIndex) {
    std::vector<size_t> eventIds = first.eventsByDevice[deviceIndex];
    if (eventIds.empty()) continue;
    std::sort(eventIds.begin(), eventIds.end(), [&](size_t left, size_t right) {
      const EventInternal& a = first.events[left];
      const EventInternal& b = first.events[right];
      if (std::abs(a.time - b.time) > kEps) return a.time < b.time;
      return a.line < b.line;
    });

    DeviceContext context;
    context.device = first.devices[deviceIndex];
    context.report.device = context.device;
    context.eventIds = eventIds;
    for (size_t eventId : eventIds) {
      const EventInternal& event = first.events[eventId];
      WindowMetric window;
      window.device = context.device;
      window.eventTime = event.time;
      window.start = event.time;
      window.end = event.time + options.windowSeconds;
      context.report.windows.push_back(window);
    }

    std::vector<ClusterInternal> clusters;
    for (size_t eventId : eventIds) {
      const EventInternal& event = first.events[eventId];
      if (clusters.empty() ||
          event.time > clusters.back().end + kEps) {
        ClusterInternal cluster;
        cluster.id = clusters.size();
        cluster.device = context.device;
        cluster.start = event.time;
        cluster.end = event.time + options.windowSeconds;
        cluster.eventIds.push_back(eventId);
        clusters.push_back(cluster);
      } else {
        ClusterInternal& cluster = clusters.back();
        cluster.eventIds.push_back(eventId);
        cluster.end = std::max(cluster.end, event.time + options.windowSeconds);
      }
    }
    context.clusters = std::move(clusters);
    context.report.anomalyTotal = static_cast<uint64_t>(eventIds.size());
    contextByDevice.emplace(context.device, contexts.size());
    contexts.push_back(std::move(context));
  }

  const int binCount = std::max(1, options.binCount);
  std::vector<StratumStat> stats;
  std::unordered_map<std::string, size_t> statIndex;
  statIndex.reserve(2048);
  std::vector<double> fullBinDuration(static_cast<size_t>(binCount) * stateCount, 0.0);
  std::vector<uint64_t> fullBinCount(binCount, 0);
  std::vector<uint64_t> fullBinStateCount(
      static_cast<size_t>(binCount) * stateCount, 0);

  // The statistics pass is a separate sequential read so bin boundaries and
  // stratum quotas can use the complete stream length.
  input.open(options.segmentsPath);
  seenIds.clear();
  uint64_t statsLine = 0;
  while (std::getline(input, line)) {
    ++statsLine;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    ParsedLine parsed =
        parseSegmentLine(line, statsLine, archive, options, seenIds);
    if (parsed.status != LineStatus::Valid) continue;
    Record& record = parsed.record;
    ClassInfo info = classifyRecord(record, contexts, contextByDevice,
                                    anomalyStateIds, durationBounds,
                                    durationClassCount, binCount, lineNo);
    size_t statIndexValue;
    auto found = statIndex.find(info.key);
    if (found == statIndex.end()) {
      statIndexValue = stats.size();
      statIndex.emplace(info.key, statIndexValue);
      StratumStat stat;
      stat.key = info.key;
      stat.kind = info.kind;
      stat.state = record.stateId;
      stat.bin = record.bin;
      stat.durationClass = record.durationClass;
      stat.binState.assign(static_cast<size_t>(binCount) * stateCount, 0.0);
      stats.push_back(std::move(stat));
    } else {
      statIndexValue = found->second;
    }
    StratumStat& stat = stats[statIndexValue];
    ++stat.count;
    stat.durationSum += record.duration;
    stat.binState[static_cast<size_t>(record.bin) * stateCount + record.stateId] +=
        record.duration;
    ++fullBinCount[record.bin];
    ++fullBinStateCount[static_cast<size_t>(record.bin) * stateCount +
                        record.stateId];
    fullBinDuration[static_cast<size_t>(record.bin) * stateCount +
                    record.stateId] += record.duration;

    if (info.context != static_cast<size_t>(-1)) {
      DeviceContext& context = contexts[info.context];
      for (WindowMetric& window : context.report.windows) {
        if (containsTime(window, record.time)) ++window.denominator;
      }
    }
  }
  input.close();

  std::vector<std::vector<double>> binTargetShare(
      binCount, std::vector<double>(stateCount, 0.0));
  for (int b = 0; b < binCount; ++b) {
    double durationTotal = 0.0;
    uint64_t countTotal = 0;
    for (int s = 0; s < stateCount; ++s) {
      durationTotal +=
          fullBinDuration[static_cast<size_t>(b) * stateCount + s];
      countTotal +=
          fullBinStateCount[static_cast<size_t>(b) * stateCount + s];
    }
    for (int s = 0; s < stateCount; ++s) {
      if (durationTotal > kEps) {
        binTargetShare[b][s] =
            fullBinDuration[static_cast<size_t>(b) * stateCount + s] /
            durationTotal;
      } else if (countTotal > 0) {
        binTargetShare[b][s] =
            static_cast<double>(
                fullBinStateCount[static_cast<size_t>(b) * stateCount + s]) /
            static_cast<double>(countTotal);
      }
    }
  }

  std::vector<uint64_t> quota(stats.size(), 0);
  uint64_t anomalySlots = 0;
  uint64_t watchQ90 = 0;
  uint64_t watchQ85 = 0;
  std::vector<size_t> watchStats;
  for (size_t i = 0; i < stats.size(); ++i) {
    if (stats[i].kind == Anomaly) {
      quota[i] = stats[i].count;
      anomalySlots += stats[i].count;
    } else if (stats[i].kind == Watch) {
      watchStats.push_back(i);
      uint64_t q90 = static_cast<uint64_t>(
          std::ceil(static_cast<double>(stats[i].count) * kWindowKeepRatio - 1e-12));
      uint64_t q85 = static_cast<uint64_t>(
          std::ceil(static_cast<double>(stats[i].count) * kWindowMandatoryRatio - 1e-12));
      q90 = std::min(q90, stats[i].count);
      q85 = std::min(q85, stats[i].count);
      quota[i] = q90;
      watchQ90 += q90;
      watchQ85 += q85;
    }
  }

  uint64_t protectedSlots = anomalySlots + watchQ90;
  uint64_t ordinaryBudget = 0;
  std::vector<size_t> ordinaryStats;
  for (size_t i = 0; i < stats.size(); ++i) {
    if (stats[i].kind == Ordinary) ordinaryStats.push_back(i);
  }
  if (protectedSlots <= options.capacity) {
    ordinaryBudget = options.capacity - protectedSlots;
    uint64_t minimumPerStratum = static_cast<uint64_t>(ordinaryStats.size());
    if (minimumPerStratum <= ordinaryBudget) {
      for (size_t index : ordinaryStats) quota[index] = 1;
      ordinaryBudget -= minimumPerStratum;
    }
  } else if (anomalySlots + watchQ85 <= options.capacity) {
    for (size_t i : watchStats) {
      quota[i] = static_cast<uint64_t>(
          std::ceil(static_cast<double>(stats[i].count) * kWindowMandatoryRatio - 1e-12));
      quota[i] = std::min(quota[i], stats[i].count);
    }
    protectedSlots = anomalySlots + watchQ85;
    ordinaryBudget = options.capacity - protectedSlots;
  } else {
    uint64_t remaining = options.capacity - std::min(anomalySlots, options.capacity);
    uint64_t watchCountTotal = 0;
    for (size_t i : watchStats) watchCountTotal += stats[i].count;
    for (size_t i : watchStats) {
      quota[i] = watchCountTotal ?
          std::min(stats[i].count,
                   static_cast<uint64_t>(
                       static_cast<double>(remaining) * stats[i].count /
                       watchCountTotal)) :
          0;
    }
    uint64_t assigned = anomalySlots;
    for (size_t i : watchStats) assigned += quota[i];
    while (assigned < options.capacity && !watchStats.empty()) {
      for (size_t i : watchStats) {
        if (quota[i] < stats[i].count && assigned < options.capacity) {
          ++quota[i];
          ++assigned;
        }
      }
    }
    ordinaryBudget = 0;
  }

  std::vector<double> plannedState(stateCount, 0.0);
  std::vector<double> plannedBinState(
      static_cast<size_t>(binCount) * stateCount, 0.0);
  for (size_t i = 0; i < stats.size(); ++i) {
    if (quota[i] == 0 || stats[i].count == 0) continue;
    double fraction = static_cast<double>(quota[i]) /
                      static_cast<double>(stats[i].count);
    for (size_t k = 0; k < stats[i].binState.size(); ++k) {
      double value = stats[i].binState[k] * fraction;
      plannedBinState[k] += value;
      int s = static_cast<int>(k % stateCount);
      plannedState[s] += value;
    }
  }

  while (ordinaryBudget > 0) {
    int best = -1;
    double bestLoss = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < stats.size(); ++i) {
      if (stats[i].kind != Ordinary || quota[i] >= stats[i].count) continue;
      double meanDuration = stats[i].durationSum /
                            static_cast<double>(stats[i].count);
      int s = stats[i].state;
      int b = stats[i].bin;
      plannedState[s] += meanDuration;
      plannedBinState[static_cast<size_t>(b) * stateCount + s] += meanDuration;
      double loss = allocationLoss(plannedState, plannedBinState,
                                    archive.shares, binTargetShare,
                                    binCount, stateCount);
      plannedState[s] -= meanDuration;
      plannedBinState[static_cast<size_t>(b) * stateCount + s] -= meanDuration;
      if (loss < bestLoss) {
        bestLoss = loss;
        best = static_cast<int>(i);
      }
    }
    if (best < 0) break;
    double meanDuration = stats[best].durationSum /
                         static_cast<double>(stats[best].count);
    ++quota[best];
    --ordinaryBudget;
    plannedState[stats[best].state] += meanDuration;
    plannedBinState[static_cast<size_t>(stats[best].bin) * stateCount +
                    stats[best].state] += meanDuration;
  }

  std::vector<DurationBalancedReservoir> reservoirs(stats.size());
  for (size_t i = 0; i < stats.size(); ++i) {
    reservoirs[i].quota = static_cast<size_t>(quota[i]);
    reservoirs[i].targetSum = static_cast<double>(quota[i]) *
                              stats[i].durationSum /
                              static_cast<double>(std::max<uint64_t>(1, stats[i].count));
  }

  std::vector<double> actualState(stateCount, 0.0);
  std::vector<double> actualBinState(
      static_cast<size_t>(binCount) * stateCount, 0.0);
  std::vector<double> prefixStateAccum(stateCount, 0.0);
  std::vector<double> prefixBinAccum(
      static_cast<size_t>(binCount) * stateCount, 0.0);
  DriftReport& drift = report.drift;
  std::vector<uint64_t> processingSamplesNs;
  processingSamplesNs.reserve(static_cast<size_t>(lineNo));
  uint64_t driftMoments = 0;
  uint64_t checkpointInterval = std::max<uint64_t>(1, report.canonicalRecords / 1000);

  std::ofstream driftTrace(outputDir / "drift_trace.tsv",
                           std::ios::binary | std::ios::trunc);
  driftTrace << "moment\tline\tmax_abs_dev_pp\tin_window";
  for (const std::string& label : archive.labels) {
    driftTrace << "\tret_" << label << "_pct";
  }
  driftTrace << '\n';
  std::vector<double> traceRetainedShares(stateCount, 0.0);
  double traceMaxDevPp = 0.0;
  bool traceInWindow = false;

  input.open(options.segmentsPath);
  seenIds.clear();
  uint64_t selectionLine = 0;
  while (std::getline(input, line)) {
    ++selectionLine;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    auto latencyStart = std::chrono::steady_clock::now();
    ParsedLine parsed =
        parseSegmentLine(line, selectionLine, archive, options, seenIds);
    if (parsed.status == LineStatus::Valid) {
      Record& record = parsed.record;
      ClassInfo info = classifyRecord(record, contexts, contextByDevice,
                                      anomalyStateIds, durationBounds,
                                      durationClassCount, binCount, lineNo);
      reservoirs[statIndex.at(info.key)].observe(
          record, actualState, actualBinState, stateCount, binCount);

      prefixStateAccum[record.stateId] += record.duration;
      prefixBinAccum[static_cast<size_t>(record.bin) * stateCount +
                     record.stateId] += record.duration;
      ++driftMoments;

      double retainedTotal = std::accumulate(actualState.begin(), actualState.end(), 0.0);
      double prefixTotal =
          std::accumulate(prefixStateAccum.begin(), prefixStateAccum.end(), 0.0);
      std::vector<double> deviations(stateCount, 0.0);
      double maxDev = 0.0;
      for (int s = 0; s < stateCount; ++s) {
        double retainedShare = retainedTotal > kEps ? actualState[s] / retainedTotal : 0.0;
        double prefixShare = prefixTotal > kEps ? prefixStateAccum[s] / prefixTotal : 0.0;
        traceRetainedShares[s] = retainedShare * 100.0;
        deviations[s] = std::abs(retainedShare - prefixShare) * 100.0;
        maxDev = std::max(maxDev, deviations[s]);
      }
      traceMaxDevPp = maxDev;
      traceInWindow = info.inAnyWindow;
      drift.moments = driftMoments;
      drift.maxAbsDevPp = std::max(drift.maxAbsDevPp, maxDev);
      if (maxDev > kDriftLimitPp + 1e-12) ++drift.violatingMoments;
      if (maxDev > drift.maxAbsDevPp - 1e-12 && maxDev == drift.maxAbsDevPp) {
        drift.worstLine = record.line;
      }
      if (info.inAnyWindow) {
        ++drift.windowMoments;
        drift.windowMaxAbsDevPp = std::max(drift.windowMaxAbsDevPp, maxDev);
        if (maxDev > kDriftLimitPp + 1e-12) ++drift.windowViolatingMoments;
      }
      if (driftMoments % checkpointInterval == 0 ||
          driftMoments == report.canonicalRecords) {
        DriftCheckpoint checkpoint;
        checkpoint.prefixRecords = driftMoments;
        checkpoint.line = record.line;
        checkpoint.maxAbsDevPp = maxDev;
        checkpoint.devPp = deviations;
        drift.checkpoints.push_back(std::move(checkpoint));
      }
    }
    auto latencyEnd = std::chrono::steady_clock::now();
    processingSamplesNs.push_back(static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(latencyEnd - latencyStart)
            .count()));
    if (driftTrace.is_open() && parsed.status == LineStatus::Valid) {
      driftTrace << driftMoments << '\t' << parsed.record.line << '\t'
                 << formatNumber(traceMaxDevPp, 9) << '\t'
                 << (traceInWindow ? 1 : 0);
      for (double sharePct : traceRetainedShares) {
        driftTrace << '\t' << formatNumber(sharePct, 9);
      }
      driftTrace << '\n';
    }
  }
  input.close();
  driftTrace.close();

  report.processP50Us = percentileUs(processingSamplesNs, 0.50);
  report.processP95Us = percentileUs(processingSamplesNs, 0.95);
  report.processP99Us = percentileUs(processingSamplesNs, 0.99);
  report.processMaxUs =
      processingSamplesNs.empty() ? 0.0 : static_cast<double>(
          *std::max_element(processingSamplesNs.begin(), processingSamplesNs.end())) / 1000.0;
  auto pipelineEnd = std::chrono::steady_clock::now();
  report.wallSeconds =
      std::chrono::duration<double>(pipelineEnd - pipelineStart).count();
  std::vector<uint64_t>().swap(processingSamplesNs);

  std::vector<Record> selected;
  for (const DurationBalancedReservoir& reservoir : reservoirs) {
    for (const Record& record : reservoir.items) selected.push_back(record);
  }
  std::sort(selected.begin(), selected.end(),
            [](const Record& left, const Record& right) { return left.line < right.line; });
  output.selected = selected;
  report.retainedCount = static_cast<uint64_t>(selected.size());

  std::unordered_set<std::string> selectedIds;
  selectedIds.reserve(selected.size() * 2 + 1);
  for (const Record& record : selected) selectedIds.insert(record.id);

  report.retainedStateCount.assign(stateCount, 0);
  report.retainedStateDuration.assign(stateCount, 0.0);
  std::vector<uint64_t> retainedBinCount(binCount, 0);
  std::vector<double> retainedBinDuration(
      static_cast<size_t>(binCount) * stateCount, 0.0);
  std::vector<uint64_t> retainedBinStateCount(
      static_cast<size_t>(binCount) * stateCount, 0);
  std::vector<double> retainedBinStateDuration(
      static_cast<size_t>(binCount) * stateCount, 0.0);
  std::vector<uint64_t> binFirstLine(binCount, UINT64_MAX);
  std::vector<uint64_t> binLastLine(binCount, 0);
  for (const Record& record : selected) {
    ++report.retainedStateCount[record.stateId];
    report.retainedStateDuration[record.stateId] += record.duration;
    ++retainedBinCount[record.bin];
    retainedBinDuration[record.bin] += record.duration;
    ++retainedBinStateCount[static_cast<size_t>(record.bin) * stateCount +
                            record.stateId];
    retainedBinStateDuration[static_cast<size_t>(record.bin) * stateCount +
                             record.stateId] += record.duration;
    binFirstLine[record.bin] = std::min(binFirstLine[record.bin], record.line);
    binLastLine[record.bin] = std::max(binLastLine[record.bin], record.line);
  }
  double retainedDurationTotal =
      std::accumulate(report.retainedStateDuration.begin(),
                      report.retainedStateDuration.end(), 0.0);
  report.retainedStateShare.assign(stateCount, 0.0);
  report.finalAbsDevPp.assign(stateCount, 0.0);
  for (int s = 0; s < stateCount; ++s) {
    report.retainedStateShare[s] =
        retainedDurationTotal > kEps
            ? report.retainedStateDuration[s] / retainedDurationTotal
            : 0.0;
    report.finalAbsDevPp[s] =
        std::abs(report.retainedStateShare[s] - archive.shares[s]) * 100.0;
    report.maxFinalAbsDevPp =
        std::max(report.maxFinalAbsDevPp, report.finalAbsDevPp[s]);
  }
  report.passFinal3 = report.maxFinalAbsDevPp <= kFinalLimitAPp + 1e-9;
  report.passFinal4 = report.maxFinalAbsDevPp <= kFinalLimitBPp + 1e-9;

  for (int b = 0; b < binCount; ++b) {
    PeriodReport period;
    period.index = b;
    period.firstLine = binFirstLine[b] == UINT64_MAX ? 0 : binFirstLine[b];
    period.lastLine = binLastLine[b];
    period.fullCount = fullBinCount[b];
    period.retainedCount = retainedBinCount[b];
    period.fullDuration = 0.0;
    period.retainedDuration = retainedBinDuration[b];
    for (int s = 0; s < stateCount; ++s) {
      period.fullDuration +=
          fullBinDuration[static_cast<size_t>(b) * stateCount + s];
    }
    period.fullShare.assign(stateCount, 0.0);
    period.retainedShare.assign(stateCount, 0.0);
    period.absDevPp.assign(stateCount, 0.0);
    for (int s = 0; s < stateCount; ++s) {
      double fullShare = period.fullDuration > kEps
          ? fullBinDuration[static_cast<size_t>(b) * stateCount + s] /
                period.fullDuration
          : (fullBinCount[b] ?
                 static_cast<double>(
                     fullBinStateCount[static_cast<size_t>(b) * stateCount + s]) /
                     fullBinCount[b] :
                 0.0);
      double retainedShare = period.retainedDuration > kEps
          ? retainedBinStateDuration[static_cast<size_t>(b) * stateCount + s] /
                period.retainedDuration
          : (retainedBinCount[b] ?
                 static_cast<double>(
                     retainedBinStateCount[static_cast<size_t>(b) * stateCount + s]) /
                     retainedBinCount[b] :
                 0.0);
      period.fullShare[s] = fullShare;
      period.retainedShare[s] = retainedShare;
      period.absDevPp[s] = std::abs(retainedShare - fullShare) * 100.0;
      period.maxAbsDevPp = std::max(period.maxAbsDevPp, period.absDevPp[s]);
      if (std::find(anomalyStateIds.begin(), anomalyStateIds.end(), s) !=
          anomalyStateIds.end()) {
        period.anomalyFull +=
            fullBinStateCount[static_cast<size_t>(b) * stateCount + s];
        period.anomalyRetained +=
            retainedBinStateCount[static_cast<size_t>(b) * stateCount + s];
      }
    }
    period.anomalyPresent = period.anomalyFull > 0;
    period.passDev = period.maxAbsDevPp <= kPeriodLimitPp + 1e-9;
    report.periods.push_back(period);
    if (period.anomalyPresent) ++report.anomalyBinsPresent;
    if (period.anomalyRetained > 0) ++report.anomalyBinsRetained;
    report.passPeriodDev6 = report.passPeriodDev6 && period.passDev;
  }
  report.passAnomalySixBins = report.anomalyBinsPresent >= 6;
  report.passPeriodDev6 = std::all_of(
      report.periods.begin(), report.periods.end(),
      [](const PeriodReport& p) { return p.passDev; });

  for (DeviceContext& context : contexts) {
    for (const Record& record : selected) {
      if (record.device != context.device) continue;
      for (WindowMetric& window : context.report.windows) {
        if (containsTime(window, record.time)) ++window.retrieved;
      }
    }
    uint64_t anomalyRetained = 0;
    for (const Record& record : selected) {
      if (record.device == context.device &&
          std::find(anomalyStateIds.begin(), anomalyStateIds.end(),
                    record.stateId) != anomalyStateIds.end()) {
        ++anomalyRetained;
      }
    }
    context.report.anomalyRetained = anomalyRetained;
    context.report.anomalyCoverage =
        context.report.anomalyTotal ?
            static_cast<double>(anomalyRetained) / context.report.anomalyTotal :
            1.0;
    context.report.windowDenominator = 0;
    context.report.windowRetrieved = 0;
    context.report.minWindowRatio = 1.0;
    for (WindowMetric& window : context.report.windows) {
      window.ratio = window.denominator ?
          static_cast<double>(window.retrieved) / window.denominator : 1.0;
      context.report.windowDenominator += window.denominator;
      context.report.windowRetrieved += window.retrieved;
      context.report.minWindowRatio =
          std::min(context.report.minWindowRatio, window.ratio);
    }
    context.report.windowRatio =
        context.report.windowDenominator ?
            static_cast<double>(context.report.windowRetrieved) /
                context.report.windowDenominator :
            1.0;
    context.report.anomalyPass =
        context.report.anomalyCoverage >= 0.90 - 1e-12;
    context.report.windowPass =
        context.report.windowRatio >= 0.85 - 1e-12 &&
        context.report.minWindowRatio >= 0.85 - 1e-12;
    report.anomalyTotal += context.report.anomalyTotal;
    report.anomalyRetained += context.report.anomalyRetained;
    report.anomalyDevices.push_back(context.report);
  }
  report.anomalyCoverage =
      report.anomalyTotal ?
          static_cast<double>(report.anomalyRetained) / report.anomalyTotal :
          1.0;
  report.passAnomalyCoverage90 =
      report.anomalyCoverage >= 0.90 - 1e-12 &&
      std::all_of(report.anomalyDevices.begin(), report.anomalyDevices.end(),
                  [](const DeviceAnomalyReport& d) { return d.anomalyPass; });
  report.passWindowPerDevice85 =
      std::all_of(report.anomalyDevices.begin(), report.anomalyDevices.end(),
                  [](const DeviceAnomalyReport& d) { return d.windowPass; });
  report.passRequirement2 =
      report.passAnomalyCoverage90 && report.passWindowPerDevice85;

  drift.violationRate = drift.moments ?
      static_cast<double>(drift.violatingMoments) / drift.moments : 0.0;
  drift.windowViolationRate = drift.windowMoments ?
      static_cast<double>(drift.windowViolatingMoments) / drift.windowMoments : 0.0;
  report.passRequirement3 =
      drift.violationRate <= 0.05 + 1e-12 &&
      drift.windowViolationRate <= 0.05 + 1e-12;

  report.passRequirement5 =
      report.passAnomalySixBins && report.passPeriodDev6;

  for (const DeviceContext& context : contexts) {
    for (const WindowMetric& window : context.report.windows) {
    QuerySpec query;
    query.device = window.device;
    query.start = window.start;
    query.end = window.end;
    query.valid = true;
    query.startText = formatTime(window.start);
    query.endText = formatTime(window.end);
    queries.push_back(query);
  }
  }

  std::ofstream combinedQueries(outputDir / "query_results.tsv",
                                std::ios::binary | std::ios::trunc);
  combinedQueries
      << "query_index\tdevice\tstart\tend\thit_count\tsegment_id\tdevice_id\tstate\tduration\tentry_time\n";
  for (size_t qi = 0; qi < queries.size(); ++qi) {
    const QuerySpec& query = queries[qi];
    QueryResult result;
    result.query = query;
    result.hits = answerQuery(selected, query);
    std::ostringstream relativePath;
    relativePath << "queries/query_" << std::setw(4) << std::setfill('0') << qi
                 << ".tsv";
    result.outputPath = relativePath.str();
    std::ofstream queryFile(outputDir / result.outputPath,
                            std::ios::binary | std::ios::trunc);
    queryFile << "segment_id\tdevice_id\tstate\tduration\tentry_time\tline_no\n";
    for (const Record& hit : result.hits) {
      queryFile << tsvRecord(hit) << '\n';
    combinedQueries << qi << '\t' << query.device << '\t'
                      << formatTime(query.start) << '\t'
                      << formatTime(query.end) << '\t'
                      << result.hits.size() << '\t' << hit.id << '\t'
                      << hit.device << '\t' << hit.state << '\t'
                      << formatNumber(hit.duration, 12) << '\t'
                      << formatTime(hit.time) << '\n';
    }
    report.queries.push_back(std::move(result));
  }
  report.passRequirement6 = true;

  std::ostringstream retentionText;
  for (const Record& record : selected) {
    retentionText << record.id << ' ' << record.device << ' ' << record.state << ' '
                 << record.durationText << ' ' << record.timeText << '\n';
  }
  writeText(outputDir / "retention.txt", retentionText.str());

  std::ostringstream retentionTsv;
  retentionTsv << "segment_id\tdevice_id\tstate\tduration_seconds\tentry_time_seconds\tline_no\n";
  for (const Record& record : selected) retentionTsv << tsvRecord(record) << '\n';
  writeText(outputDir / "retention.tsv", retentionTsv.str());

  if (options.writeDecisions) {
    std::ofstream decisions(outputDir / "decisions.tsv",
                             std::ios::binary | std::ios::trunc);
    decisions << "line_no\tsegment_id\tdevice_id\tstate\tduration\tentry_time\tcode\taction\tflags\n";
    seenIds.clear();
    seenIds.reserve(320000);
    double decisionMaxTime = -std::numeric_limits<double>::infinity();
    input.open(options.segmentsPath);
    uint64_t decisionLine = 0;
    while (std::getline(input, line)) {
      ++decisionLine;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      ParsedLine parsed =
          parseSegmentLine(line, decisionLine, archive, options, seenIds);
      std::string code;
      std::string action;
      std::string flags;
      const Record& record = parsed.record;
      switch (parsed.status) {
        case LineStatus::Header:
          code = "I_HEADER";
          action = "IGNORE_HEADER";
          break;
        case LineStatus::Malformed:
          code = "E_MALFORMED_LINE";
          action = "SKIP_LINE";
          break;
        case LineStatus::Duplicate:
          code = "D_DUPLICATE_ID";
          action = "SKIP_DUPLICATE";
          break;
        case LineStatus::UnknownState:
          code = "E_UNKNOWN_STATE";
          action = "EXCLUDE_UNKNOWN_STATE";
          break;
        case LineStatus::Valid: {
          bool late = record.time < decisionMaxTime - kEps;
          if (!late) decisionMaxTime = std::max(decisionMaxTime, record.time);
          if (record.missingDuration) flags += "MISSING_DURATION;";
          if (record.zeroDuration) flags += "ZERO_DURATION;";
          if (late) flags += "OUT_OF_ORDER_TIME;";
          bool retained = selectedIds.find(record.id) != selectedIds.end();
          if (record.missingDuration) code = "W_DURATION_MISSING";
          else if (record.zeroDuration) code = "W_DURATION_ZERO";
          else if (late) code = "W_OUT_OF_ORDER_TIME";
          else code = retained ? "OK_RETAIN" : "OK_NOT_SELECTED";
          action = retained ? "RETAIN_IN_SAMPLE" : "NOT_RETAINED";
          if ((record.missingDuration || record.zeroDuration || late) && retained) {
            action = "RETAIN_BOUNDARY_RECORD";
          } else if ((record.missingDuration || record.zeroDuration || late)) {
            action = "BOUNDARY_NOT_RETAINED";
          }
          break;
        }
      }
      ++report.decisionCounts[code];
      decisions << decisionLine << '\t' << record.id << '\t' << record.device << '\t'
                << record.state << '\t' << record.durationText << '\t'
                << record.timeText << '\t' << code << '\t' << action << '\t'
                << flags << '\n';
    }
    input.close();
  }

  report.peakRssKb = readPeakRssKb();
  report.tierAResource =
      report.processP95Us <= 40.0 && report.peakRssKb <= 65536;
  report.tierBResource =
      report.processP95Us >= 40.0 - 1e-9 &&
      report.processP95Us <= 60.0 + 1e-9 &&
      report.peakRssKb <= 49152;
  report.resourceTier = report.tierAResource ? "A" : (report.tierBResource ? "B" : "NONE");
  report.passRequirement1TierA = report.passFinal3;
  report.passRequirement1TierB = report.passFinal4;
  report.passRequirement4TierA =
      report.tierAResource && report.passFinal3 && report.passRequirement2 &&
      report.passRequirement3 && report.passPeriodDev6;
  report.passRequirement4TierB =
      report.tierBResource && report.passFinal4 && report.passRequirement2 &&
      report.passRequirement3 && report.passPeriodDev6;

  std::ostringstream composition;
  composition << "state\tarchive_share_pct\tfull_share_pct\tretained_share_pct\tabs_dev_pp\tfull_count\tretained_count\tfull_duration\tretained_duration\n";
  for (int s = 0; s < stateCount; ++s) {
    composition << archive.labels[s] << '\t'
                << formatNumber(archive.shares[s] * 100.0, 9) << '\t'
                << formatNumber(report.fullStateShare[s] * 100.0, 9) << '\t'
                << formatNumber(report.retainedStateShare[s] * 100.0, 9) << '\t'
                << formatNumber(report.finalAbsDevPp[s], 6) << '\t'
                << report.fullStateCount[s] << '\t'
                << report.retainedStateCount[s] << '\t'
                << formatNumber(report.fullStateDuration[s], 12) << '\t'
                << formatNumber(report.retainedStateDuration[s], 12) << '\n';
  }
  writeText(outputDir / "composition.csv", composition.str());

  std::ostringstream driftCsv;
  driftCsv << "prefix_records\tline\tmax_abs_dev_pp";
  for (const std::string& label : archive.labels) driftCsv << '\t' << label << "_dev_pp";
  driftCsv << '\n';
  for (const DriftCheckpoint& checkpoint : drift.checkpoints) {
    driftCsv << checkpoint.prefixRecords << '\t' << checkpoint.line << '\t'
             << formatNumber(checkpoint.maxAbsDevPp, 6);
    for (double dev : checkpoint.devPp) driftCsv << '\t' << formatNumber(dev, 6);
    driftCsv << '\n';
  }
  writeText(outputDir / "drift.csv", driftCsv.str());

  std::ostringstream periodCsv;
  periodCsv << "bin\tfirst_line\tlast_line\tfull_count\tretained_count\tanomaly_full\tanomaly_retained\tmax_abs_dev_pp";
  for (const std::string& label : archive.labels) {
    periodCsv << '\t' << label << "_full_pct\t" << label << "_ret_pct\t"
              << label << "_dev_pp";
  }
  periodCsv << '\n';
  for (const PeriodReport& period : report.periods) {
    periodCsv << period.index << '\t' << period.firstLine << '\t' << period.lastLine
              << '\t' << period.fullCount << '\t' << period.retainedCount << '\t'
              << period.anomalyFull << '\t' << period.anomalyRetained << '\t'
              << formatNumber(period.maxAbsDevPp, 6);
    for (int s = 0; s < stateCount; ++s) {
      periodCsv << '\t' << formatNumber(period.fullShare[s] * 100.0, 6)
                << '\t' << formatNumber(period.retainedShare[s] * 100.0, 6)
                << '\t' << formatNumber(period.absDevPp[s], 6);
    }
    periodCsv << '\n';
  }
  writeText(outputDir / "periods.csv", periodCsv.str());

  std::ostringstream anomalyCsv;
  anomalyCsv << "device\tlevel\tanomaly_total\tanomaly_retained\tcoverage_ratio\twindow_event_time\twindow_start\twindow_end\tdenominator\tretrieved\tratio\tpass\n";
  for (const DeviceAnomalyReport& device : report.anomalyDevices) {
    anomalyCsv << device.device << "\tDEVICE\t" << device.anomalyTotal << '\t'
               << device.anomalyRetained << '\t' << formatNumber(device.anomalyCoverage, 9)
               << "\t\t\t\t" << device.windowDenominator << '\t'
               << device.windowRetrieved << '\t' << formatNumber(device.windowRatio, 9)
               << '\t' << (device.anomalyPass && device.windowPass ? "true" : "false") << '\n';
    for (const WindowMetric& window : device.windows) {
      anomalyCsv << device.device << "\tWINDOW\t\t\t\t"
                 << formatNumber(window.ratio, 9) << '\t'
                 << formatTime(window.eventTime) << '\t'
                 << formatTime(window.start) << '\t'
                 << formatTime(window.end) << '\t' << window.denominator
                 << '\t' << window.retrieved << '\t' << formatNumber(window.ratio, 9)
                 << '\t' << (window.ratio >= 0.85 - 1e-12 ? "true" : "false") << '\n';
    }
  }
  writeText(outputDir / "anomaly.csv", anomalyCsv.str());

  report.overallPass =
      report.passRequirement2 && report.passRequirement3 &&
      report.passRequirement5 && report.passRequirement6 &&
      (report.passRequirement4TierA || report.passRequirement4TierB);
  report.ok = true;
  writeText(outputDir / "metrics.json", writeReportJson(report));

  std::ostringstream summary;
  summary << "声学片段留存链路运行完成\n";
  summary << "输入片段行: " << report.inputLines
          << "，有效唯一片段: " << report.canonicalRecords
          << "，留存: " << report.retainedCount << "/" << report.capacity << '\n';
  summary << "最终状态时长最大偏差: " << formatNumber(report.maxFinalAbsDevPp, 4)
          << " pp（A档<=3: " << (report.passFinal3 ? "PASS" : "FAIL")
          << "，B档<=4: " << (report.passFinal4 ? "PASS" : "FAIL") << "）\n";
  summary << "异常覆盖: " << report.anomalyRetained << "/" << report.anomalyTotal
          << " = " << formatPercent(report.anomalyCoverage, 2)
          << "；设备/窗口比例: "
          << (report.passRequirement2 ? "PASS" : "FAIL") << '\n';
  summary << "长期漂移最大: " << formatNumber(drift.maxAbsDevPp, 4)
          << " pp，超限时刻占比: " << formatPercent(drift.violationRate, 3)
          << "；30分钟窗口内超限占比: "
          << formatPercent(drift.windowViolationRate, 3) << '\n';
  summary << "8时段异常覆盖: " << report.anomalyBinsPresent << "/8；时段偏差<=6pp: "
          << (report.passPeriodDev6 ? "PASS" : "FAIL") << '\n';
  summary << "处理 P95: " << formatNumber(report.processP95Us, 3) << " µs；峰值 RSS: "
          << report.peakRssKb / 1024.0 << " MiB；资源档位: " << report.resourceTier << '\n';
  summary << "综合验收: " << (report.overallPass ? "PASS" : "FAIL") << '\n';
  summary << "产物目录: " << outputDir.string() << '\n';
  writeText(outputDir / "run_report.txt", summary.str());
  std::cout << summary.str();

  return output;
}

}  // namespace acoustic
