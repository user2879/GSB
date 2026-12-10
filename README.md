# 叶片杆系带状方程批量求解内核（blade_batch）

面向气动外形迭代中的沿展向离散杆系有限元批次：一次读取 1–2000 个本地二进制
带状模型（节点数 400–9000，半宽 h=2–7，窄长杆系与短宽接头段任意混排），
并行完成带状 LU 求解、逐模型加权二范数残差校验与状态判定，按输入顺序输出
解向量、残差、状态以及批次级 JSON/TSV 汇总。所有可解模型的独立 NumPy
复核相对残差 ≤ 1e-10（本机典型值 1e-16 量级），不可解模型只给状态、
不输出被当作有效位移的向量。

本仓库自带二进制格式规范、批次生成器、独立 NumPy 校验器与一键验收脚本；
验收脚本 `tools/acceptance.py` 逐条编码题面第 2–8 条的判定谓词。

## 目录

- `src/blade_solver.h/.cpp`：确定性带状求解器（无主元快速 LU + 带状部分主元
  GEPP + 长双精度迭代精化 + 加权残差门限与状态分类）。
- `src/batch_format.h/.cpp`：`BLDBATCH`/`BLDSOL01` 二进制格式、`pread` 并行
  扫描与直接载入、解记录序列化。
- `src/main.cpp`：批量管线（原子序号窃取的工作线程池、有序完成槽、主线程
  按序 `write` 输出、JSON/TSV 报告、耗时与峰值 RSS 统计、CLI）。
- `tools/make_batch.cpp`：与格式配套的批次数据生成器（含边界/病态场景与
  真值向量）。
- `tools/verify_batch.py`：独立 NumPy float64 校验器（重算加权相对残差、
  记录顺序/身份/状态契约、真值误差）。
- `tools/acceptance.py`：端到端验收（构建、造数、校验、确定性、三档性能
  谓词），写出 `work/acceptance-result.json`。
- `tools/run_acceptance.sh`：配置构建并运行验收的薄封装。
- `tests/test_solver.cpp`：求解器单元测试（`blade_tests` / `ctest`）。

## 构建

环境：Linux（WSL Ubuntu 22.04 验证）、g++（C++17）、CMake ≥ 3.16、POSIX
线程；`tools/verify_batch.py` 与 `tools/acceptance.py` 需要 Python 3 与
NumPy（`python3 -c "import numpy"` 可用）。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure   # 可选：单元测试
```

Release 目标启用 `-O3 -DNDEBUG -march=native -fno-math-errno`（目标机为
x86-64 + FMA/AVX2；`-march=native` 让显式 `std::fma` 内联为 FMA 指令，
显著降低带状消元耗时）。若在不支持 FMA 的机器上构建，可删除
`CMakeLists.txt` 中的 `-march=native`，正确性与残差界限不变，仅性能下降。

## 快速使用

```bash
# 1) 生成一组验收负载（也可以使用建模工具按下方格式导出的 .blb）
build/blade_make_batch large4 work/large4.blb          # 2000 个 h=4, n=4000..9000
build/blade_make_batch small4 work/small4.blb           # 500 个 h=4, n=400..2000
build/blade_make_batch large7 work/large7.blb          # 2000 个 h=7, n=4000..9000
build/blade_make_batch pathological work/pathological.blb

# 2) 批量求解（默认线程数 = 物理核数，本机 8；可用 --threads 覆盖）
build/blade_batch work/large4.blb work/out-large4 --threads 8

# 3) 独立校验残差/顺序/状态/真值
python3 tools/verify_batch.py work/large4.blb \
  --solutions work/out-large4/solutions.bls \
  --report    work/out-large4/batch_report.json \
  --expected  work/large4.blb.expected.json
```

输出目录包含：

- `solutions.bls`：`BLDSOL01` 二进制结果（按输入索引顺序的记录流）。
- `batch_report.json`：逐模型 `index/model_id/status/solvable/
  relative_residual/half_width/node_count/refinement_iterations/
  minimum_diagonal_row_ratio/minimum_pivot_scale_ratio/solution_offset/reason`，
  批次 `status_counts`、`timing_ms`、`peak_rss_kib/mib`、线程数等。
- `batch_summary.tsv`：同样的逐条列表（制表符分隔，便于人工筛查），末尾
  `#` 注释行给出整批耗时与峰值内存。

stdout 单行机器可读摘要：
`BLADE_BATCH ok input=... models=2000 solved=2000 unsolvable=0 batch_ms=...
scan_ms=... load_cpu_ms=... solve_cpu_ms=... write_ms=... peak_rss_mib=...
threads=8 ...`。

### CLI

```
blade_batch <batch.blb> [output-dir] [options]
  --output-dir DIR        输出目录（默认 <输入名>.blade-out）
  --threads N             工作线程数（默认物理核数，上限 16 且不超过模型数）
  --queue-cap N           历史兼容参数，当前调度为原子序号窃取
  --chunk-models N        --queue-cap 的旧别名
  --report-name NAME      默认 batch_report.json
  --solution-name NAME    默认 solutions.bls
  --summary-name NAME     默认 batch_summary.tsv
  -h, --help
```

## 一键验收

```bash
tools/run_acceptance.sh                 # 构建 + 完整验收（默认 5 次计时轮）
# 或
python3 tools/acceptance.py --runs 5 --warmup 1 --threads 8
```

验收脚本会：构建（除非 `--no-build`）；在 `work/acceptance-data/` 缺少
数据时用 `blade_make_batch` 生成 `smoke/single/repeat/pathological/mixed/
small4/large4/large7`；运行单元测试；对四个边界场景做 NumPy 全量校验与
期望状态比对；断言单模型批次、重复模型四条独立记录、病态分布
`{SOLVED:2, SINGULAR:4, UNSTABLE_PIVOT:1}`；对 `large4` 做 `--threads 1`
与 `--threads 8` 的 `solutions.bls` SHA-256 逐字节一致性比对；对三个性能
负载各做 1 次预热 + N 次计时，取 `timing_ms.batch_pipeline` 均值与
`peak_rss_mib` 最大值，按下表精确判定；最后写
`work/acceptance-result.json` 并在全部通过时打印
`ACCEPTANCE_RESULT PASS`、退出码 0。

## 二进制格式规范（v1，小端）

所有多字节整数/浮点均为小端；目标运行环境 x86-64 小端，加载时直接
`pread` 进目标向量（零拷贝解码），格式层在非小端主机上保留逐元素解码
回退。

### 批次文件 `BLDBATCH`

32 字节文件头：

| 偏移 | 长度 | 字段 | 说明 |
|---:|---:|---|---|
| 0 | 8 | magic | ASCII `BLDBATCH` |
| 8 | 4 | version | u32 = 1 |
| 12 | 4 | model_count | u32，1..2000 |
| 16 | 4 | header_size | u32 = 32 |
| 20 | 4 | flags | u32 = 0 |
| 24 | 8 | reserved | 全 0 |

随后是 `model_count` 条**连续**的模型记录，每条以 40 字节记录头开始：

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 4 | record_size（u32，含 40 字节头；范围 40..256MiB） |
| 4 | 4 | id_length（u32，≤4096） |
| 8 | 4 | node_count n（u32，题面 400..9000；格式层允许 ≤100000） |
| 12 | 2 | half_width h（u16，2..7） |
| 14 | 1 | weight_kind（u8：0=使用头部基准；1=携带 n 个权重） |
| 15 | 1 | storage_layout（u8，=0 按行稠密居中带状） |
| 16 | 8 | weighted_baseline（f64，模型自带加权二范数口径基准） |
| 24 | 4 | coefficient_count（u32 = n·(2h+1)） |
| 28 | 4 | weight_count（u32：0 或 n） |
| 32 | 4 | flags（u32，保留 0） |
| 36 | 4 | reserved（u32，0） |

40 字节头之后的载荷按顺序紧凑排列：

1. `model_id`：`id_length` 字节 UTF-8；
2. `node_ids`：`n` 个 `i64`（节点编号，求解器不依赖其数值顺序）；
3. `coefficients`：`n·(2h+1)` 个 f64，**按行稠密、居中带状**存放，
   行主序，步长 `stride = 2h+1`；第 `i` 行第 `k` 个槽对应全局列
   `j = i - h + k`，即 `A[i][j] = coef[i*stride + k]`；越界槽
   （`j<0` 或 `j>=n`）必须为 0；
4. `rhs`：`n` 个 f64 右端向量；
5. 若 `weight_count == n`：`weights`：`n` 个 f64 逐行权重。

记录总长度必须严格等于
`40 + id_len + 8n + 8·n(2h+1) + 8n + (weighted ? 8n : 0)`，
且所有记录恰好覆盖到文件尾；扫描阶段会完整校验这些约束，任何结构损坏
都以非零退出码报错，而不是静默产出错误位移。

### 结果文件 `BLDSOL01`

16 字节文件头：magic `BLDSOL01`（8）+ version u32=1 + count u32。
每条记录严格按输入索引顺序写出：

| 长度 | 字段 |
---:|---|
| 4 | input_index（u32，等于该记录在批次中的序号） |
| 4 | id_length（u32） |
| 4 | node_count n（u32） |
| 4 | status（i32，见下表） |
| 8 | relative_residual（f64；不可解时为求解器给出的诊断值或 0） |
| id_length | model_id UTF-8 字节（与输入逐字一致） |
| `8n`（仅 status==0） | 解向量 x 的 n 个 f64（小端原生字节） |

**不可解记录不附加解向量**；校验器据此区分“明确判定不可解”与
“带向量的可解模型”。

| status | 名称 | 含义 | 是否输出有效位移 |
|---:|---|---|---|
| 0 | `SOLVED` | 求解并通过该模型自身加权相对残差 ≤ 1e-10 | 是 |
| 1 | `UNSTABLE_PIVOT` | 带宽内主元过小/非有限，GEPP 仍无法稳定分解 | 否 |
| 2 | `SINGULAR` | 零矩阵或带宽内出现精确零主元/零对角 | 否 |
| 3 | `UNSTABLE_RESIDUAL` | 分解可做但残差无法收敛到合同界限（极端刚度比） | 否 |
| 4 | `INVALID_MODEL` | 头部/数组与合同不一致 | 否 |

## 残差口径与求解流程

每个模型使用**它自己的**加权二范数分母，不做批次级统一口径：

- 若记录头 `weighted_baseline` 为正有限值，分母直接取该基准；
- 否则若携带 `weights`，分母取 `‖w·b‖₂`；
- 否则分母取 `‖b‖₂`。

相对残差定义为 `‖w·(b − A x)‖₂ / denominator`（无权重时 `w≡1`），
用 double 逐行 `fma` 计算；`tools/verify_batch.py` 用独立 NumPy float64
按相同定义复核，并要求报告残差与 NumPy 重算值之差满足
`|cpp − np| ≤ 1e-12 + 1e-6·max(rel,1e-30)`。

单模型求解是纯函数式确定性流程（`BandEngine` 每工作线程一个、缓冲复用）：

1. 合同校验（n/h/步长/数组长度/有限性），失败 → `INVALID_MODEL`；
2. **快速无主元居中带状 LU**：在原 `n×(2h+1)` 行布局上原地消元，
   仅消 `i+1..i+h` 行、更新列 `i+1..i+h`，无填充越带；同时统计
   `matrix_scale`、`min_diagonal_row_ratio`、`min_pivot_scale_ratio`；
   主元健康门限 `|pivot| > scale·1e-14`，并要求 double 加权相对残差
   ≤ 1e-11 才接受为 `SOLVED`（大负载全部走此路径，残差 ~1e-16，
   0 次精化）；
3. 快速路径不满足时回退**滑动窗口带状 GEPP**（窗口宽 `5h+4`，行数据
   随行交换映射），随后用 `long double` 扩展精度残差驱动最多 4 次
   迭代精化（目标 1e-13）；
4. 最终仅当有限相对残差 ≤ **1e-10** 才判定 `SOLVED` 并保留解向量；
   零主元 → `SINGULAR`；主元失败 → `UNSTABLE_PIVOT`；极端对角/主元
   比例且精化仍不紧 → `UNSTABLE_RESIDUAL`，并清空解向量。

算法不跳过任何模型、不按规模区间放宽界限；病态模型由生成器
`pathological` 场景与外部真实数据中的近奇异杆端覆盖。

## 并行与内存设计

- **扫描与定位**：主线程用 `open`+`fstat` 后以 `pread` 读取 32B 头并
  顺序扫描 40B 记录头，得到仅约 2000 项的 `RecordLocation` 索引（含绝对
  偏移与全部头部字段），同时完成结构校验；热缓存下扫描约 3–7 ms。
- **无锁式负载均衡**：工作线程对原子序号 `next_index` 做 `fetch_add`
  窃取下一个模型，天然适配同批内 h=2..7 与 n=400..9000 的任意混排
  （大小模型耗时差可达数十倍，静态分片会长尾）。
- **直接载入**：每个 worker 用 `pread` 把 id/node_ids/coefficients/rhs/
  weights 直接读入复用的 `ModelInput` 向量，消除“整记录 payload 缓冲 +
  二次解码拷贝”和单线程读瓶颈；多线程对同一 fd 的 `pread` 因带显式
  偏移而无需共享文件偏移。
- **有序输出**：worker 在线程内完成求解并把完整 `BLDSOL01` 记录序列化为
  `std::string`，发布到 `CompletionSlots[index]`；主线程按 0..count-1
  顺序取出，对预序列化字节做一次 `write()`（带短写循环），保证
  `solutions.bls` 物理顺序即输入顺序。槽位按序释放，乱序积压只含
  在途/少量已完成作业，不缓存整批结果。
- **内存上限**：不做整文件 mmap/读入；每线程仅持有一个 `ModelInput`
  （容量随最大模型复用）、一个 `BandEngine` 工作缓冲与一条输出记录；
  `mallopt(M_ARENA_MAX,2)` 限制 glibc arena 膨胀。实测 t=8 三大负载
  峰值 RSS 约 7–35 MiB（验收取各轮最大值仍远低于各档内存线）。
- **确定性**：每个模型只由一个线程处理，求解算法与浮点运算顺序固定；
  输出按索引排序。`large4` 的 `--threads 1` 与 `--threads 8/16`
  `solutions.bls` SHA-256 逐字节一致（验收自动比对 t1 与 t8）。

## 验收档位映射（题面第 3–6 条）

计时指标统一取报告 `timing_ms.batch_pipeline`（= stdout `batch_ms`）：
从批次头扫描开始，到全部解记录按序写出并关闭 `solutions.bls` 为止的
整段墙钟时间（含扫描、并行载入/求解/序列化、有序写出、线程汇合）；
不含进程启动、参数解析与报告 JSON/TSV 写盘。性能轮次先预热 1 次再计时
N 次（默认 N=5），档位判定使用计时轮均值 `t_mean` 与各轮峰值 RSS 的
最大值 `rss_max`（保守口径）。残差界限在任何档位、任何并发度下均为
≤ 1e-10，由 `verify_batch.py` 对每一个可解模型独立复核。

**第 3/4 条 — B4/2000（h=4，n=4000..9000），合法组合为以下任一：**

| 谓词 | 时间 | 峰值 RSS |
|---|---|---|
| R3 主档 | `t_mean ≤ 400 ms` | `rss_max ≤ 96 MiB` |
| R3 中时段 | `120 ≤ t_mean ≤ 200 ms` | `rss_max ≤ 80 MiB` |
| R3 省内存档 | `48 ≤ rss_max ≤ 64 MiB` | `t_mean ≤ 600 ms` |
| R4 快速放宽 | `t_mean ≤ 120 ms` | `rss_max ≤ 128 MiB` |
| R4 慢档边界 | `t_mean > 200 ms` | `rss_max ≤ 80 MiB`（无时间上限） |

`tools/acceptance.py::evaluate_large4` 对上述五条取并集。

**第 5 条 — B4/500（h=4，n=400..2000）：** `t_mean ≤ 120 ms` 且
`rss_max ≤ 48 MiB`（两条同时满足，无放宽）。大负载使用的默认
`--threads 8` 资源组合在小批上同样满足（实测约 20–25 ms、约 10–25 MiB）。

**第 6 条 — B7/2000（h=7，n=4000..9000），任一：**

- `t_mean ≤ 500 ms` 且 `rss_max ≤ 160 MiB`；或
- `t_mean ≤ 900 ms` 且 `rss_max ≤ 128 MiB`。

`tools/acceptance.py::evaluate_large7` 对两组取并集。

### 本机实测参考（AMD Ryzen 7 6800H，8 物理核/16 线程，WSL Ubuntu 22.04，
共享机器负载 2–5，数据热缓存，`--threads 8`，预热后多轮）

| 负载 | batch 均值 | 典型区间 | 峰值 RSS | 独立 NumPy 最大残差 |
|---|---:|---:|---:|---:|
| small4 / 500 | ~20–25 ms | 16–35 ms | ~7–25 MiB | ~6e-16 |
| large4 / 2000 | ~235–270 ms | 212–310 ms | ~18–27 MiB | ~6e-16 |
| large7 / 2000 | ~400–480 ms | 386–520 ms | ~24–34 MiB | ~7e-16 |

机器被其他会话抢占或数据冷缓存时单轮可能出现尖峰（冷启动首轮扫描/读入
可达秒级）；验收以预热后的多轮均值判定，且 B4 在低 RSS 下对
`t>200 ms & RSS≤80 MiB` 边界无时间上限、B7 有 `≤900 ms & ≤128 MiB`
兜底，任何情况下残差门限不放宽。以 `tools/acceptance.py` 当次运行写出的
`work/acceptance-result.json` 为准。

## 测试与校验

- `build/blade_tests`（或 `ctest --test-dir build`）：求解器单元测试，
  打印 `UNIT_TESTS_OK`。
- 对 `smoke/single/repeat/pathological/mixed/small4/large4/large7` 运行
  `tools/verify_batch.py --expected <scenario>.blb.expected.json`：
  全部模型残差、报告残差一致性、记录顺序、状态字符串、不可解无向量、
  期望可解性与（边界场景）真值向量误差均通过时打印 `VERIFY_OK`。
- 可选内存检查：用独立构建目录加 `-DCMAKE_CXX_FLAGS="-fsanitize=address,
  undefined -fno-omit-frame-pointer"` 构建后运行边界场景，ASan/UBSan
  无报告（已验证）。

## 复现实验的提示

- 大文件（large4 ≈ 1.14 GB，large7 ≈ 1.77 GB）由生成器约 10 秒生成；
  固定场景与默认种子可复现同样字节。
- 计时请用热缓存 + 预热 + 多轮取均值；避免在同一块盘上并发写入大量
  旧输出目录造成缓存冲刷。验收脚本每个负载固定复用
  `work/acceptance-runs/perf_<profile>/` 输出目录。
- 线程扫描建议 `--threads 6/7/8/10/12`：本机 8 物理核下 t=8 综合最优
  （large7 对超线程/外部抢占最敏感）；线程数只影响耗时与内存统计，
  不影响解与判定。

## 许可证与来源

本仓库为任务交付代码；`tools/make_batch.cpp` 生成的批次数据格式即本文档
定义的 `BLDBATCH`/`BLDSOL01` v1 合同，外部建模工具只需按该规范导出二进制
即可直接喂给 `blade_batch`。
