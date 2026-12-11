#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "acoustic/parse.hpp"
#include "acoustic/record.hpp"

namespace acoustic {

struct Options {
  std::string segmentsPath;
  std::string archivePath;
  std::string outputDir = "acoustic-output";
  std::string queriesPath;
  uint64_t capacity = 4000;
  double windowSeconds = 1800.0;
  int binCount = 8;
  int durationClassCount = 12;
  std::string durationUnit = "auto";
  uint64_t seed = 0x5eed'1234'5678'9abcULL;
  std::vector<std::string> anomalyStates;
  std::vector<QuerySpec> queries;
  bool writeDecisions = true;
};

struct DriftCheckpoint {
  uint64_t prefixRecords = 0;
  uint64_t line = 0;
  double maxAbsDevPp = 0.0;
  std::vector<double> devPp;
};

struct DriftReport {
  uint64_t moments = 0;
  uint64_t violatingMoments = 0;
  double violationRate = 0.0;
  double maxAbsDevPp = 0.0;
  uint64_t worstLine = 0;
  uint64_t windowMoments = 0;
  uint64_t windowViolatingMoments = 0;
  double windowViolationRate = 0.0;
  double windowMaxAbsDevPp = 0.0;
  std::vector<DriftCheckpoint> checkpoints;
};

struct WindowMetric {
  std::string device;
  double eventTime = 0.0;
  double start = 0.0;
  double end = 0.0;
  uint64_t denominator = 0;
  uint64_t retrieved = 0;
  double ratio = 0.0;
};

struct DeviceAnomalyReport {
  std::string device;
  uint64_t anomalyTotal = 0;
  uint64_t anomalyRetained = 0;
  double anomalyCoverage = 0.0;
  uint64_t windowDenominator = 0;
  uint64_t windowRetrieved = 0;
  double windowRatio = 0.0;
  double minWindowRatio = 0.0;
  bool anomalyPass = false;
  bool windowPass = false;
  std::vector<WindowMetric> windows;
};

struct PeriodReport {
  int index = 0;
  uint64_t firstLine = 0;
  uint64_t lastLine = 0;
  uint64_t fullCount = 0;
  uint64_t retainedCount = 0;
  double fullDuration = 0.0;
  double retainedDuration = 0.0;
  uint64_t anomalyFull = 0;
  uint64_t anomalyRetained = 0;
  bool anomalyPresent = false;
  std::vector<double> fullShare;
  std::vector<double> retainedShare;
  std::vector<double> absDevPp;
  double maxAbsDevPp = 0.0;
  bool passDev = false;
};

struct QueryResult {
  QuerySpec query;
  std::vector<Record> hits;
  std::string outputPath;
};

struct Report {
  bool ok = false;
  std::string error;
  std::string schema = "acoustic-archive-report/v1";

  uint64_t inputLines = 0;
  uint64_t headerLines = 0;
  uint64_t malformedLines = 0;
  uint64_t duplicateLines = 0;
  uint64_t unknownStateLines = 0;
  uint64_t missingDurationLines = 0;
  uint64_t zeroDurationLines = 0;
  uint64_t outOfOrderLines = 0;
  uint64_t canonicalRecords = 0;
  uint64_t retainedCount = 0;
  uint64_t capacity = 4000;

  double processP50Us = 0.0;
  double processP95Us = 0.0;
  double processP99Us = 0.0;
  double processMaxUs = 0.0;
  uint64_t peakRssKb = 0;
  double wallSeconds = 0.0;
  std::string resourceTier = "A";
  bool tierAResource = false;
  bool tierBResource = false;

  std::vector<std::string> stateLabels;
  std::vector<double> archiveShare;
  std::vector<uint64_t> fullStateCount;
  std::vector<double> fullStateDuration;
  std::vector<double> fullStateShare;
  std::vector<uint64_t> retainedStateCount;
  std::vector<double> retainedStateDuration;
  std::vector<double> retainedStateShare;
  std::vector<double> finalAbsDevPp;
  double maxFinalAbsDevPp = 0.0;
  bool passFinal3 = false;
  bool passFinal4 = false;

  std::vector<PeriodReport> periods;
  int anomalyBinsPresent = 0;
  int anomalyBinsRetained = 0;
  bool passAnomalySixBins = false;
  bool passPeriodDev6 = false;

  std::vector<std::string> anomalyStateLabels;
  uint64_t anomalyTotal = 0;
  uint64_t anomalyRetained = 0;
  double anomalyCoverage = 0.0;
  bool passAnomalyCoverage90 = false;
  std::vector<DeviceAnomalyReport> anomalyDevices;
  bool passWindowPerDevice85 = false;

  DriftReport drift;
  std::vector<QueryResult> queries;
  std::map<std::string, uint64_t> decisionCounts;

  bool passRequirement1TierA = false;
  bool passRequirement1TierB = false;
  bool passRequirement2 = false;
  bool passRequirement3 = false;
  bool passRequirement4TierA = false;
  bool passRequirement4TierB = false;
  bool passRequirement5 = false;
  bool passRequirement6 = true;
  bool overallPass = false;
};

struct PipelineOutput {
  Report report;
  std::vector<Record> selected;
};

PipelineOutput runPipeline(const Options& options);
std::vector<Record> loadRetentionTsv(const std::string& path);
std::vector<Record> answerQuery(const std::vector<Record>& retention,
                                const QuerySpec& query);
std::string writeReportJson(const Report& report);

}  // namespace acoustic
