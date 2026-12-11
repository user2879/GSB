#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "acoustic/engine.hpp"
#include "acoustic/parse.hpp"

using namespace acoustic;

namespace fs = std::filesystem;

void testParsing() {
  Archive archive;
  std::string path = "/tmp/acoustic_test_archive.txt";
  {
    std::ofstream out(path);
    out << "state,duration_share\n";
    out << "idle_long,0.52\n";
    out << "switching,0.31\n";
    out << "impact,0.17\n";
  }
  assert(parseArchiveFile(path, archive));
  assert(archive.labels.size() == 3);
  assert(std::abs(archive.shares[0] - 0.52) < 1e-12);
  assert(archive.stateId("impact") == 2);

  TimeParse millis = parseTimeToken("1733800000000");
  assert(millis.ok && std::abs(millis.seconds - 1733800000.0) < 1e-6);
  TimeParse iso = parseTimeToken("2026-12-11 08:00:00");
  assert(iso.ok && iso.seconds > 1.7e9);
  (void)millis;
  (void)iso;
  DurationParse duration = parseDurationToken("300ms");
  assert(duration.ok && std::abs(duration.value - 0.3) < 1e-12);
  DurationParse missing = parseDurationToken("");
  assert(missing.ok && missing.missing && duration.value == 0.0);
  assert(looksLikeAnomalyState("异常冲击", {}));
  assert(looksLikeAnomalyState("ABNORMAL_IMPACT", {}));
}

void testQueryOrdering() {
  std::vector<Record> records;
  for (uint64_t line = 1; line <= 4; ++line) {
    Record record;
    record.id = "S" + std::to_string(line);
    record.device = "D1";
    record.state = "ok";
    record.duration = 1.0;
    record.time = 100.0 + static_cast<double>(line);
    record.line = line;
    records.push_back(record);
  }
  QuerySpec query;
  query.device = "D1";
  query.start = 101.0;
  query.end = 103.0;
  query.valid = true;
  auto hits = answerQuery(records, query);
  assert(hits.size() == 2);
  assert(hits[0].id == "S2");
  assert(hits[1].id == "S3");

  QuerySpec empty;
  empty.device = "D9";
  empty.start = 0;
  empty.end = 1000;
  empty.valid = true;
  assert(answerQuery(records, empty).empty());
}

void testSmallPipeline() {
  fs::path root = fs::temp_directory_path() / "acoustic_core_test";
  fs::remove_all(root);
  fs::create_directories(root);
  fs::path segments = root / "segments.txt";
  fs::path archive = root / "archive.txt";
  {
    std::ofstream seg(segments);
    for (int i = 0; i < 40; ++i) {
      std::string state = (i % 5 == 0) ? "异常冲击" : (i % 3 == 0 ? "切换" : "空载");
      double duration = (state == "空载") ? 100.0 + i : (state == "切换" ? 1.0 : 0.5);
      double time = 1733800000.0 + i * 60.0;
      seg << "S" << i << " D" << (i % 2) << ' ' << state << ' ' << duration << ' '
          << time << '\n';
    }
    seg << "S0 D0 异常冲击 0.5 1733800000.0\n";
    seg << "SBAD D0 未知状态 1 1733800001\n";
    seg << "SBROKEN only three fields\n";
  }
  {
    std::ofstream arc(archive);
    arc << "空载 0.80\n切换 0.15\n异常冲击 0.05\n";
  }

  Options options;
  options.segmentsPath = segments.string();
  options.archivePath = archive.string();
  options.outputDir = (root / "out").string();
  options.capacity = 20;
  options.binCount = 8;
  options.durationClassCount = 4;
  std::ostringstream pipelineStdout;
  std::streambuf* savedCoutBuffer = std::cout.rdbuf(pipelineStdout.rdbuf());
  PipelineOutput result = runPipeline(options);
  std::cout.rdbuf(savedCoutBuffer);
  assert(result.report.ok);
  assert(fs::exists(root / "out" / "retention.tsv"));
  assert(fs::exists(root / "out" / "decisions.tsv"));
  assert(fs::exists(root / "out" / "metrics.json"));
  assert(result.report.duplicateLines >= 1);
  assert(result.report.unknownStateLines >= 1);
  assert(result.report.malformedLines >= 1);
  assert(result.report.retainedCount <= 20);
  assert(!result.report.anomalyDevices.empty());

  QuerySpec query;
  query.device = "D0";
  query.start = 1733800000.0;
  query.end = 1733801800.0;
  query.valid = true;
  auto hits = answerQuery(result.selected, query);
  for (const Record& hit : hits) {
    assert(hit.device == "D0");
    assert(hit.time >= query.start - 1e-9 && hit.time <= query.end + 1e-9);
    (void)hit;
  }
}

int main() {
  testParsing();
  testQueryOrdering();
  testSmallPipeline();
  std::cout << "acoustic_tests: all tests passed\n";
  return 0;
}
