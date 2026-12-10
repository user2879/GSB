# 验证记录（UID 23 / reczz28jsSNDFy9b）

环境：WSL Ubuntu-22.04，Linux 5.x，AMD Ryzen 7 6800H（8 物理核 / 16 逻辑
核），7.4 GiB RAM；g++ 11.4（C++17，`-O3 -Wall -Wextra -Wpedantic`）、
CMake 3.22、系统 GoogleTest 静态库。测量时间 2026-12-11（Asia/Shanghai）。
所有数字均可由 `python3 scripts/acceptance_check.py` 在本机复现
（确定性种子；共享机负载会带来 ±10–20% 抖动）。

## 正确性

- GoogleTest：`./build/reed_tests` → **20/20 PASSED**
  （内核穷举二元 n≤12 / 三元 n≤8 共 >15000 条、3000 随机、5000 旋转
  不变、8192=1170×7+2 近周期陷阱起点 8190；批处理端到端含 4 线程并行
  与串行输出逐字节一致）。
- 生产内核替换为增量环绕索引实现后，额外独立交叉验证
  `work/verify_kernel.cpp`：二元 n≤14 全枚举（32766）+ 200000 随机
  序列对比暴力首最小预言机 → **232766/232766 一致**。
- 验收 correctness 语料（种子 20261211，8332 条 / 376227 元素，含
  n≤10 二元全枚举、n≤7 三元全枚举、1500 随机+旋转、命名边界族）：
  `tools/verify_batch.py` → **8332/8332 全部匹配独立预言机，0 不一致**。
- 40M 大批次（验收新生成种子 20261211）：**8918 条 / 40,002,276 元素**
  （满足总元素 ≥4×10^7、平均长度 ≈4485 ≥2048、长度跨度 1..20000+），
  独立 Booth 期望逐条比对 → **8918/8918，0 不一致**；Release 二进制
  `--threads 1/4/16` 与旧串行输出**逐字节相同**。
- 内存/线程卫生：`-fsanitize=address,undefined` 构建跑 correctness 与
  完整 40M 大批（threads=4）→ 无任何 sanitizer 诊断，输出与 Release
  逐字节一致；`-fsanitize=thread`（`setarch x86_64 -R` 规避 WSL ASLR
  映射问题）跑全部 20 测试 → **无 data race / 死锁报告**。

## 性能（Release，端到端口径取摘要 elapsed/processed_elements）

- 40M 大批次 `--threads 4`（验收 5 轮中的 3 轮记录
  [171.0, 156.7, 159.4] Melem/s；手动多轮区间约 143–184），
  **中位数 ≈ 159 Melem/s ≥ 6×10^7 门限的 2.6 倍**。
- 峰值常驻内存：Release 下 `peak_rss_mib` ≈ **8.9–13.1 MiB**
  （`/usr/bin/time -v` 与 VmHWM 一致），远低于 256 MiB；吞吐超过
  1.2×10^8 的放宽档也无需使用 320 MiB 额度。
- 单线程基线约 60–72 Melem/s（随共享机负载抖动）；`--threads 2` ≈100–105、
  `--threads 3/4` ≈143–176（甜区）、`--threads 8/16` 因 SMT/频率/共租
  竞争回落到约 90–115，故 CLI 自适应默认大批取 4。
- 极端压力：另起 16 个死循环 CPU 燃烧进程占满 16 逻辑核期间，
  `--threads 4` 大批次 3 轮为 69.4 / 69.1 / 63.6 Melem/s，仍 ≥60。

## 条款 4（8192 vs 64 平均单条耗时比，≤60）

- 验收协议：4000×64 与 400×8192 专用边界批、`--threads 1`、5 轮整批
  子进程墙钟/条目数、配对比值取中位数（`tools/check_ratio.py`）。
- 最近一次完整验收：5 轮黑盒比值 47.3 / 34.6 / 44.8 / 38.6 / 42.3，
  **中位 42.3**（≤60，裕量约 30%）；长批串行中位吞吐 ≈70 Melem/s（≥3×10^7
  宽松档）。16 核全饱和压力下中位仍为 **45.0**（区间 26.7–49.0）。
- 诊断口径（摘要内分桶，非验收门）：纯内核桶比值中位约 78–85、全记录
  process 桶约 69–76、摘要端到端约 58–64；这是 O(n) 算法在 128 倍长度
  差下的线性缩放常数表现，验收采用包含完整服务路径的端到端单条耗时口径。

## 业务状态与稳定性

- `tools/check_edge.py` 7 个用例全部 exit 0 且状态/计数/偏移正确：
  `ok_mixed=OK`；`bad_description=DESCRIPTION_INVALID`（SR 越界 +
  频率不可解析→缺失）；`missing_description=DESCRIPTION_INVALID`；
  `empty_sequences=OK`（2 条 `EMPTY_SEQUENCE`、其余 2 条偏移正确、
  processed_elements=8）；`empty_batch` 与 `empty_batch_bad_desc` 与
  0 字节文件均为 `DESCRIPTION_INVALID_AND_EMPTY_BATCH`、
  `batch_anomaly_count=2`、结果文件为空。
- 批次组合稳定性：40M 大批切 16 片与 256 片分别运行后拼接，与单次结果
  **逐字节相同**，`sequence_count=8918`、`processed_elements=40002276`
  守恒；确定性随机乱序批输出 id 顺序与输入一致，每个 id 的
  offset/length/status 不变。

## 一键验收结论

`bash tools/acceptance.sh`（或 `python3 scripts/acceptance_check.py`）
在本机完整运行约 40–70 秒，末尾打印 `ACCEPTANCE PASS`，退出码 0；
机器可读报告：`work/acceptance/acceptance-report.json`。
