# CAL64 计量校准批次归档内核

单进程、流式、定长 64 B 记录的计量校准批次归档与对账工具（C++17 + CMake，仅用标准库与 POSIX）。
解决题面中的四类对账事故：跨文件延续批次被重复求和、文件尾部半条被静默丢弃、
全零测量扇区被当成正常检定值、按文件切块导致的条数/耗时两难。

> 说明：本工作区初始只包含题面 `README.md` 与任务元数据，未随附题面所述的真实
> `.bin` 批文件与登记清单。因此工程按题面语义定义了带 `CAL6` 魔数的 `CAL64-RECORD-V1`
> 64 B 线格式（见 [`docs/FORMAT.md`](docs/FORMAT.md)），并提供仅用 Python 标准库的
> 语料生成器与独立 truth 验收器，形成“生成契约数据 → 归档 → 独立对账”的完整闭环。
> 接入真实线格式时，只需替换 `include/calbatch/format.hpp` 的字段解码，成帧、聚合、
> 分类与差异归因层保持不变。原题面原文保存在 [`docs/ORIGINAL_PROMPT.md`](docs/ORIGINAL_PROMPT.md)。

## 能力对照（题面 8 条要求）

- **单遍流式扫描**：POSIX `open/read/fstat`，读缓冲即 `--chunk-size`（默认 1 MiB），
  不整文件载入；`RecordFramer` 跨任意读取块拼接 64 B 记录，块边界落在站号/批次号中间
  也不漏判、重判。
- **按 `(station_id,batch_id)` 聚合**：同一批次跨 12–40 个文件延续只产出一条批次结论；
  两站记录同文件交错由同一 map 键自然归属；站点合计恒等于其各批次采信条数之和，
  `identity_difference=0`、`duplicate_batch_conclusions=0`。
- **三类显式分类**：`ZERO_MEASUREMENT_SECTOR`（测量区 40 B 全零）、
  `TRUNCATED_TAIL_RECORD`（EOF 残留 1–63 B，给出绝对起止偏移并尽量解出站批）、
  `MALFORMED_RECORD`（坏 magic / 非法 sample_count）。全部写
  `classifications.tsv/.jsonl`，`admissible=false`，一律不计入采信条数。
- **逐站逐批差异与处置**：`differences.tsv` + `archive_report.txt` 给出登记值、实收值、
  差值、证据来源文件与处置码，明确区分 `REPAIR_FILE_TAIL_ONLY`（只补尾部）与
  `REQUEST_FULL_BATCH_RETRANSMISSION`（整批补传），并覆盖未登记站批与超限计数不符。
- **性能—内存双组合**：默认 Release 构建在 400 MiB / 655 万条规模下墙钟约 1 s 量级、
  峰值 RSS 约 15 MiB，同时轻松满足组合 A（≤22 s / ≤128 MiB）与组合 B（≤38 s / ≤72 MiB）。
- **切块不变性**：验收在 `4096/4097/65537/1048576/8388608` 五种粒度下逐字节比较
  四张语义表；C++ 单测对 1..160 B 固定块长与 300 组随机切分做偏移级断言。

## 目录结构

```
CMakeLists.txt              CMake 工程（core 静态库 + CLI + 单测 + ctest smoke）
include/calbatch/
  format.hpp                64 B CAL6 记录编解码、小端、RecordFramer、peakRss
  ledger.hpp                登记清单数据结构与解析接口
  archive.hpp               归档选项/结果/报告结构与 ArchiveEngine
  output.hpp                分类 sink 与七类输出写入接口
src/
  format.cpp / ledger.cpp / archive.cpp / output.cpp / main.cpp
tests/test_core.cpp         26k+ 项断言：往返、成帧切分、清单、端到端聚合、超限
tools/
  generate_corpus.py        tiny / edge / stress 语料 + ledger.tsv + truth.json
  smoke_test.py             CTest 冒烟（生成 tiny→运行→断言→4KiB 一致性）
  acceptance.py             全量端到端验收（ctest + edge 矩阵 + stress 性能）
docs/FORMAT.md              线格式、分类口径、清单列、输出与处置码完整说明
docs/ORIGINAL_PROMPT.md     原始题面备份
```

## 构建

要求 Linux（WSL Ubuntu）、g++（C++17）、CMake ≥ 3.16；无第三方依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

产物：`build/calbatch_archive`、`build/calbatch_tests`。

## 命令行

```bash
./build/calbatch_archive \
  --input data/batch_00.bin data/batch_01.bin ./more_dir \
  --manifest ledger.tsv \
  --out out/run-001 \
  --chunk-size 1MiB
```

- `--input/-i`：一个或多个 `.bin/.dat` 文件或目录（目录递归一层、按文件名排序、去重）；
  首个位置参数可为兼容性子命令 `archive`；也支持 `--input=PATH` 形式。
- `--manifest/-m`：实验室逐站批次登记清单（TSV/CSV/分号/竖线/空白，中英文表头）。
- `--out/-o`：结论输出目录（自动创建）。
- `--chunk-size`：读取粒度，接受纯字节数或 `4KiB / 4097 / 1MiB / 8MiB` 等
  `B|KB|KiB|MB|MiB|GB|GiB` 后缀；默认 `1MiB`。
- 成功时 stdout 打印一行机器可读 JSON 摘要；业务发现差异不视为失败，仅用法/IO/解析错误返回非零。

## 生成语料

```bash
# 最小冒烟语料（2 文件，交错 + 跨文件 + 全零 + 尾部）
python3 tools/generate_corpus.py --profile tiny --work-dir /tmp/cal-tiny

# 故障矩阵（6 文件，覆盖全部异常类别与 5 类处置码，附带 truth.json）
python3 tools/generate_corpus.py --profile edge --work-dir /tmp/cal-edge

# 规格性能语料：20 文件 × 20 MiB = 400 MiB，25 个站批键轮询交错、每键 262144 条
python3 tools/generate_corpus.py --profile stress --work-dir /tmp/cal-stress
```

生成器每次会清空目标 `data/*.bin`，可安全重复运行；`truth.json` 记录每站批应有采信数、
超限数、分类偏移、注入差异与期望动作。

## 一键验收

```bash
python3 tools/acceptance.py
```

该命令会（已构建时直接复用 `build/`）：运行 CTest；在 edge 语料上跑 5 种切块并做
182 项 truth/一致性断言；生成 400 MiB stress 语料，跑 3 轮默认粒度计时并按
**子进程墙钟 + 二进制自报峰值 RSS** 判定 A/B 组合；再跑 4 KiB 与 8 MiB 切块比较语义表。
报告写入 `acceptance-work/acceptance-report.json`，全部通过时最后一行输出 `ACCEPTANCE PASS`。

常用开关：`--edge-only`（只跑功能矩阵）、`--quick-stress`（25×8 MiB=200 MiB 开发快验）、
`--timing-attempts 1`、`--skip-ctest`、`--skip-build`、`--build-dir build`。

## 实测资源（本机 WSL Ubuntu，16 核，Release）

最近一次 `python3 tools/acceptance.py` 全量结果：**245/245 检查通过，`ACCEPTANCE PASS`**
（报告见 `acceptance-work/acceptance-report.json`；该目录为生成物，已在 `.gitignore`）。

Stress 语料：20 个 `.bin` × 20 MiB = 400 MiB（419,430,400 B），6,553,600 条 64 B 记录，
5 站 × 5 批 = 25 个站批键轮询交错，每键 262,144 条，登记清单逐条精确吻合。

| 运行 | 子进程墙钟 | 引擎内部计时 | 峰值 RSS | 语义表差异 |
|---|---:|---:|---:|---:|
| 默认 `--chunk-size 1MiB` 第 1 轮 | 0.858 s | 0.854 s | 15.1 MiB | — |
| 默认 `1MiB` 第 2 轮 | 0.512 s | 0.508 s | 15.1 MiB | — |
| 默认 `1MiB` 第 3 轮 | 0.531 s | 0.527 s | 15.1 MiB | — |
| `--chunk-size 4096` | 0.615 s | — | 15.2 MiB | 0 |
| `--chunk-size 8388608` | 0.572 s | — | 15.2 MiB | 0 |

- 组合 A（≤22 s / ≤128 MiB）与组合 B（≤38 s / ≤72 MiB）均以数倍到数十倍余量成立；
  峰值 RSS 仅为组合 B 上限的约 21%、组合 A 上限的约 12%（要求 8 的高占用区间不触及，且全部一致性门槛在所有切块/轮次下无条件成立）。
- Edge 故障矩阵 5 种切块（4096/4097/65537/1048576/8388608）端到端墙钟均 ≤ 0.024 s，
  四张语义表逐字节一致；5 个注入异常站点全部被差异明细覆盖且处置码正确。
- 规模区间上界抽测：`--stress-files 40 --stress-mib-per-file 30`（40 文件 × 30 MiB =
  1200 MiB ≈ 1.17 GiB，19,660,800 条）下，热跑墙钟 1.72–2.11 s（首轮含页缓存建立 3.21 s）、
  峰值 RSS 约 12 MiB；25 站批每批 786,432 条、每站 3,932,160 条全部吻合，
  4 KiB/1 MiB/8 MiB 三张语义表逐字节一致。
- 上述为桌面级 WSL 机器、数据刚由生成器写入（页缓存较热）的典型值；同机并行任务会带来
  噪声，但相对 22 s/38 s 阈值仍有一个数量级以上余量。验收脚本默认跑 3 轮计时，任一轮达标即通过。

## 设计要点

- **内存有界**：常驻内存主要是一个读块缓冲（默认 1 MiB；`--chunk-size 8MiB` 时约 8 MiB）
  与少量聚合表；400 MiB 语料峰值 RSS 约 15 MiB，远低于组合 B 的 72 MiB 上限。
- **耗时低**：每记录仅一次定长解码与一次 `std::map` 聚合；无逐记录堆分配、无整文件读入、
  无多线程协调开销，单进程即可在秒级完成 GiB 级流。
- **可证明的一致性**：成帧器把“切块”从正确性变量中彻底消除；单元测试穷举小块切分，
  验收脚本在端到端层做表级哈希/字节比对与 truth 多重集合对账。
- **归因可执行**：每个异常站批都有状态码、动作码、数值差与来源文件证据；
  管理员可直接据 `REPAIR_FILE_TAIL_ONLY` 划定补传范围，或据
  `REQUEST_FULL_BATCH_RETRANSMISSION` 要求站端整批重传。
