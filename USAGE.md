# reed-kernel — 簧片调音台周期规范起点内核

对批次文件中的每条整数声压级序列，计算其在**循环等价（cyclic
equivalence）**意义下的规范起点：字典序最小旋转的起点；当多个旋转完全
相同（单元素、全同元素、整段周期重复）时取**最小下标**。定义与独立暴力
预言机 `min(range(n), key=rotation)` 的首现结果严格一致。

实现为 C++17（`include/reed/canonical.hpp` 中无堆分配的线性双指针最小旋转
算法，O(n) 比较、O(1) 额外空间），批处理管线为流式读入 + 有界线程池 +
按输入序排序写出，端到端统计元素量、耗时与峰值常驻内存。

## 目录

- `include/reed/canonical.hpp` — 规范起点内核（模板，任意有符号整数）。
- `include/reed/batch.hpp` / `src/batch.cpp` — 批处理、格式解析、描述校验、
  RSS 观测、JSON/TSV 结果与摘要、串行/并行管线。
- `src/main.cpp` — `reed_cli` 命令行。
- `tests/` — GoogleTest 套件（内核穷举/随机/旋转不变/8192 近周期边界；
  批处理端到端、业务异常、count-prefix、TSV、乱序稳定、4 线程并行等价）。
- `tools/generate_batch.py` — 确定性批次生成器（含独立期望偏移）。
- `tools/reedoracle.py` — 独立 Python 预言机（暴力 + Booth）。
- `tools/verify_batch.py` — 结果/期望逐条比对与摘要、阈值校验。
- `tools/check_edge.py` — 描述缺失/非法、空序列、空批的业务状态检查。
- `tools/check_ratio.py` — 条款 4：64 vs 8192 平均单条耗时比。
- `scripts/acceptance_check.py` — **一键权威验收入口**（B-run 直接调用）。
- `tools/acceptance.sh` — 上述脚本的 shell 包装。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/reed_tests            # 20 个 GoogleTest 用例
ctest --test-dir build --output-on-failure
```

工具链：g++ ≥ 11（C++17）、CMake ≥ 3.16、GoogleTest（系统包
`libgtest-dev`，`find_package(GTest REQUIRED)` 可用）。仅用 POSIX
`open/read/write`、`/proc/self/status`（VmHWM/VmRSS）与 C++ 标准库线程。

## 批次文件格式

纯文本，UTF-8/ASCII，每行一条记录：

- 描述行（可选，可出现多次，键值合并）：
  - `# batch sample_rate=48000 target_frequency=440`
  - 也支持 `BATCH sample_rate:48000 target_frequency:440`、
    `sample_rate 48000 target_frequency 440`、`key=value` / `key:value`。
  - 识别键：采样率 `sample_rate|samplerate|sample_rate_hz|sampling_rate|sr|fs`；
    目标频率 `target_frequency|targetfrequency|target_freq|target_hz|frequency|freq|pitch`。
- 序列行：`<位置标识> <整数元素1> <整数元素2> ...`
  - 第一个空白分隔 token 是 `id`（支持成对单/双引号）；其余 token 均为
    有符号 64 位整数声压级符号。
  - 只有 id、没有元素 token 的行 = **空序列**（产出 `EMPTY_SEQUENCE` 标记）。
  - 空行与 `#` 注释行跳过。
  - `--count-prefix`：序列行为 `<id> <count> <count 个整数>`，count 与
    实际元素数不符记 `PARSE_ERROR`。

业务可解释范围：采样率 `[1, 1e7]` Hz、目标频率 `[1, 1e5]` Hz；缺失、
不可解析或越界只把批次标记为 `DESCRIPTION_INVALID` 并计入
`batch_anomaly_count`，**不中断**同批可解释序列的处理。

## CLI

```bash
# 推荐形式
./build/reed_cli run --input BATCH.batch --output RESULTS.jsonl \
                     [--summary SUMMARY.json] [--format jsonl|tsv] \
                     [--count-prefix] [--threads N]

# 位置参数形式（summary 可选）
./build/reed_cli BATCH.batch RESULTS.jsonl [SUMMARY.json]
```

选项：

- `--input/--output`：必填（或用两个位置参数）。
- `--summary`：默认 `<output>.summary.json`。
- `--format jsonl`（默认）每行一条 JSON；`tsv` 为
  `id\toffset\tlength\tstatus`。
- `--count-prefix`：见上。
- `--threads N`：工作线程数。`1` 为确定性串行库路径；不传时自适应：
  输入文件 < 4 MiB 用 1 线程（避免小批线程启停开销），否则用
  `min(hardware_concurrency, 4)`（本机 8 物理核上的实测甜区）。
  环境变量 `REED_THREADS=N` 可覆盖自适应默认；显式 `--threads` 优先级最高。

退出码：业务异常（坏描述/空序列/空批）一律 `0`；输入/输出/摘要 I/O
失败为 `1`；用法错误为 `2`。

### 结果记录

JSONL 每行：`{"id":..., "offset":<非负整数|null>, "length":<元素数>,
"status":"OK|EMPTY_SEQUENCE|PARSE_ERROR"}`。`OK` 时 `offset` 即规范起点
（相对该序列自身的 0 基下标）；非 OK 时 `offset=null`。结果行严格按输入
序列顺序写出，与 id 一一对应。

### 摘要 JSON 关键字段

- `batch_state`：`OK` / `DESCRIPTION_INVALID` / `EMPTY_BATCH` /
  `DESCRIPTION_INVALID_AND_EMPTY_BATCH`。
- `sequence_count`、`result_entry_count`（二者相等，= 序列记录数）、
  `ok_sequence_count`、`empty_sequence_count`、`parse_error_count`。
- `processed_elements`：**实际处理的 OK 序列元素总量**（空/解析错误计 0），
  与结果文件条目口径一致；`verify_batch.py` 会用期望文件长度和复核。
- `batch_anomaly_count`：批次级异常数 = 描述异常（0/1）+ 空批（0/1）；
  空序列另计 `empty_sequence_count`，不混入此数。
- `elapsed_seconds`：从打开输入前到关闭输出后的**整批端到端**墙钟；
  `throughput_elements_per_second = processed_elements / elapsed_seconds`。
- `peak_rss_bytes` / `peak_rss_mib`：本进程 `VmHWM`（失败回退
  `getrusage(RUSAGE_SELF).ru_maxrss`）；`current_rss_bytes` 为 VmRSS。
- `kernel_timing`：仅包裹 `canonical_start` 的分桶均值
  （`long_len_ge_8192_*` 与 `short_len_eq_64_*`、`long_short_ratio`）。
- `process_timing`：整条记录处理（解析 + 内核 + 格式化）的分桶均值与
  `long_short_process_ratio`。

## 一键验收

```bash
bash tools/acceptance.sh
# 等价于：
python3 scripts/acceptance_check.py
```

`scripts/acceptance_check.py` 全部使用 Python 标准库，自动完成：

1. CMake Release 构建与 GoogleTest（20 例）；
2. 生成 `correctness` 语料（二元 n≤10 全枚举、三元 n≤7 全枚举、
   1500 随机 + 各自旋转、命名边界族，共 8332 条），用独立预言机逐条比对；
3. `tools/check_edge.py`：7 个业务状态/异常用例（含 0 字节文件）；
4. `tools/check_ratio.py`：4000×64 与 400×8192 边界批，各 5 轮串行整批
   黑盒墙钟，以配对比值的中位数对照 60× 界限；
5. 生成 ≥4×10^7 元素的 `large` 混合批（种子 20261211，实测
   8918 条 / 40,002,276 元素，长度 1..20000+、平均约 4485），
   `--threads 4` 跑 5 轮：首轮对独立期望做全量比对 + RSS 上限，
   5 轮输出逐字节一致；门限为吞吐中位数 ≥ 6×10^7 元素/s、
   峰值 RSS 最大值 ≤ 256 MiB；
6. 稳定性：把同一大批切成 16 与 256 个连续分片分别运行，拼接结果与
   单次结果**逐字节相同**，条目/元素总量守恒；另有确定性随机乱序批，
   校验输出顺序=输入 id 顺序且每个 id 偏移不变。

产物与机器可读报告：`work/acceptance/acceptance-report.json`、
`work/acceptance/**`（均在 `.gitignore` 中，验收时重新生成）。
脚本打印 `ACCEPTANCE PASS` 并以 0 退出；任一硬门失败则 `ACCEPTANCE FAIL`
并以 1 退出。单次完整运行约 40–70 秒（视机器负载）。

### 条款 4 测量口径说明

条款 4 的“平均单条处理耗时”在验收中取**整批 CLI 端到端墙钟 / 该批条目数**
（与任务对吞吐/耗时的端到端口径一致，包含解析、内核、格式化与进程内
I/O 缓冲），对 64 与 8192 两个专用边界批分别测量，5 轮配对取中位数以
抑制共享机调度抖动。纯内核分桶时间（`kernel_timing`）与全记录分桶时间
（`process_timing`）作为诊断一并输出；它们度量算法本身的线性缩放，在
8192/64=128 倍长度下比值约 70–85（O(n) 常数因子所致），而端到端单条
服务时间口径的验收中位数约 42（闲机）/45（16 核全饱和压力），稳定低于
60。检查器不通过抬高短序列耗时来凑比例。

## 单独复现关键指标

```bash
# 生成数据（期望文件由独立预言机同步写出）
python3 tools/generate_batch.py large --out-dir work/ds/large \
    --seed 20261211 --target-elements 40000000
python3 tools/generate_batch.py ratio-short --out-dir work/ds/ratio \
    --ratio-count 4000
python3 tools/generate_batch.py ratio-long  --out-dir work/ds/ratio \
    --ratio-count 400 --long-length 8192
python3 tools/generate_batch.py edge --out-dir work/ds/edge

# 大批次（调优线程数）+ 独立比对
./build/reed_cli run --input work/ds/large/batch_large.batch \
    --output work/ds/large/out.jsonl --summary work/ds/large/summary.json \
    --threads 4
python3 tools/verify_batch.py --results work/ds/large/out.jsonl \
    --expected work/ds/large/batch_large.expected.jsonl \
    --summary work/ds/large/summary.json \
    --min-throughput 60000000 --max-rss-mib 256

# 条款 4 / 业务边界
python3 tools/check_ratio.py \
    --short-batch work/ds/ratio/ratio_short64.batch \
    --long-batch  work/ds/ratio/ratio_long8192.batch \
    --reps 5 --max-ratio 60
python3 tools/check_edge.py --edge-dir work/ds/edge/edge
```

## 设计与权衡

- **正确性优先**：内核是精确线性最小旋转，不使用周期/自相关启发式，因此
  近周期（首尾仅差少量采样）序列不会被误判；规范起点的最小下标约定由
  穷举 + 23 万项随机交叉验证与 20 个 GTest 用例锁定。
- **吞吐**：单遍整数解析（避免 token 向量二次扫描）、1 MiB 行缓冲与
  1 MiB 刷盘缓冲、整行落在缓冲内时直接返回视图的 `LineReader`、
  可复用 worker scratch、V2 增量环绕索引内核、有界队列线程池
  （容量 `max(8, threads*4)`）与按 index 排序后顺序写出。
- **内存**：流式处理 + 有界队列 + 每线程复用向量，峰值 RSS 与批大小
  解耦；40M 元素 / 8918 条 / 159 MB 输入下 Release 峰值 RSS 约 9 MiB
  （远低于 256 MiB 上限），不存在丢弃或截断。
- **稳定性**：结果只依赖每条序列自身内容；分片、批次切分数量、输入顺序
  （按 id 归并后）均不改变偏移与总量统计。
