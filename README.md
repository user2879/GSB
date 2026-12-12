# Strain Screen：食用菌选育区间交集筛查内核

这是一个可在 Linux/WSL 本机单进程运行的 C++17 批处理内核。它按菌株所属培养基
加载目标区间集合，计算每株基因区间与目标区间的交集，输出逐株基数、候选目标区间、
候选菌株区间、边界状态和可回查的批次摘要。

实现状态：已完成。`ctest` 13 项通过；`tools/acceptance.py` 在独立 Python 参考
实现上完成极小、中等、上限、边界、反序和三片拆分验收，三档资源界限同时通过。

## 快速运行

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure

# 五株冒烟语料：空区间、全重复、部分重复、单区间与正常株
build/strain_screen screen \
  --strains examples/smoke/strains.tsv \
  --intervals examples/smoke/intervals.tsv \
  --targets examples/smoke/targets.tsv \
  --out work/results/smoke
python3 tools/verify_results.py \
  --results work/results/smoke --reference examples/smoke/reference.tsv

# 生成确定性语料与独立参考清单
python3 tools/generate_corpus.py --tier large --out work/corpus/large

# 整批筛查
build/strain_screen screen \
  --strains work/corpus/large/strains.tsv \
  --intervals work/corpus/large/intervals.tsv \
  --targets work/corpus/large/targets.tsv \
  --out work/results/large

# 用不链接 C++ 内核的独立参考实现逐株核对
python3 tools/verify_results.py \
  --results work/results/large \
  --reference work/corpus/large/reference.tsv

# 按菌株标识直接回查
build/strain_screen query --results work/results/large --strain-id S000777

# 查看本批耗时、峰值 RSS、条件版本与状态计数
build/strain_screen summary --results work/results/large

# 完整验收：三档性能、独立参考、边界、反序与拆分
tools/run_acceptance.sh
```

## 统计口径

- 坐标是**闭区间**。两个区间相交当且仅当
  `max(a.start, b.start) <= min(a.end, b.end)`；恰好共享一个端点也算相交。
- `intersection_cardinality` 默认是**命中的不同目标区间标识数**：一个目标区间只要
  与菌株任一区间相交就计一次，菌株内重复区间不会把基数抬高。
- `candidate_interval_ids` 是菌株侧命中的不同区间标识集合；需要以菌株侧成员数排序时
  使用 `--cardinality-side strain`。
- 目标标识或菌株区间标识重复时，成员集合按标识去重；逐株基数与候选成员集合均可在
  同一份结果中核对。
- 链方向默认不参与相交判定。`--strand-policy same` 与
  `--strand-policy opposite` 可显式切换；`.` 按通配方向处理。
- 逐株结果按 `intersection_cardinality` 降序、`strain_id` 升序排列。候选目标标识
  与候选菌株区间标识各自按标识升序排列。

## 状态与不静默跳过

每个在 `strains.tsv` 中登记的菌株都会产出一行结果，状态只由该菌株自身区间决定：

| 状态 | 含义 |
| --- | --- |
| `normal` | 至少两个区间，且坐标/方向组合均不重复 |
| `empty_intervals` | 登记区间数为 0，仍输出交集基数 0 |
| `single_interval` | 恰好一个登记区间 |
| `all_duplicate_intervals` | 至少两个区间，但全部是同一坐标/方向组合 |
| `duplicate_intervals` | 至少两个区间，存在部分重复 |

培养基在目标文件中找不到时，结果给出 `target_condition_found=false`，保留原状态和
交集基数 0，不会把菌株从清单中删除。声明区间数与实际区间行数不一致、未知菌株引用、
重复菌株标识等输入错误会直接失败并给出行号，不做部分成功。

## 批级摘要

`summary.json` 与 `summary.txt` 同时包含：

- `batch_elapsed_ms`：从读入批次开始，到逐株结果和全部候选清单写完并关闭；
- `peak_rss_mib`：`/proc/self/status` 的 `VmHWM` 峰值常驻内存；
- 登记/处理菌株数与区间数、`silently_skipped_strain_count`、全部状态计数；
- `used_conditions` 中每个培养基的 `condition_version` 与 `target_version`；
- 目标侧/菌株侧候选成员总数及结果 FNV-1a 哈希。

命令还会在标准输出给出单行机器可读摘要，例如：

```text
STRAIN_SCREEN ok batch_id=large strains=1200 intervals=614400 conditions=3 \
batch_ms=1273.086 peak_rss_mib=62.652 no_silent_skip=true out=work/results/large
```

## 实测验收

最近一次 release 构建、独立参考核对与资源结果记录在
`work/acceptance-result.json`：

| 档位 | 规模 | 整批耗时 | 峰值 RSS | 界限 |
| --- | --- | ---: | ---: | --- |
| 极小 | 16 株 × 8 区间，16 个目标 | 5.7 ms（进程外 10.4 ms） | 3.9 MiB | 40 ms / 64 MiB |
| 中等 | 300 株 × 128 区间，2×64 目标 | 84.1 ms | 8.3 MiB | 4.5 s / 256 MiB |
| 上限 | 1200 株 × 512 区间，3×256 目标 | 1273.1 ms | 62.7 MiB | 18 s / 448 MiB |

上限批次 614,400 个区间全部处理，空区间/重复/单区间边界批、反序输入和三片拆分母批
均与独立参考零错配。反序输入的两份逐株主产物按字节完全一致。

## 输入输出

输入是三张带表头的 TSV/CSV/分号分隔表：菌株表、区间表和目标表。完整字段、边界语义
和全部输出文件见 [docs/FORMAT.md](docs/FORMAT.md)。算法与资源设计见
[docs/DESIGN.md](docs/DESIGN.md)。

主要输出文件：

- `strains.jsonl`：按排名排列的逐株完整 JSON，可直接供程序和回查使用；
- `strains.tsv`：同内容的表格视图，候选成员以逗号分隔；
- `ranking.tsv`：带批内排名的简要候选清单；
- `candidate_targets.tsv`、`candidate_intervals.tsv`：展开后的成员集合；
- `strain_index.tsv`：菌株标识到排名/基数/状态的索引；
- `summary.json`、`summary.txt`：批级耗时、峰值内存、版本和计数。

## 目录

- `include/strain_screen/engine.h`：纯 C++ 筛查接口与结果模型；
- `include/strain_screen/tsv_io.h`：本地语料加载接口；
- `src/engine.cpp`：目标索引、区间并集、逐株筛查与稳定排序；
- `src/tsv_io.cpp`：宽松分隔符、字段校验、显式空菌株与声明数核对；
- `src/main.cpp`：`screen` / `query` / `summary` CLI、输出与 RSS 统计；
- `tests/test_engine.cpp`：GoogleTest 单元与加载器测试；
- `tools/generate_corpus.py`：确定性四档语料与独立参考生成器；
- `tools/verify_results.py`：独立逐株一致性校验器；
- `tools/split_corpus.py`：确定性拆分子批工具；
- `tools/acceptance.py`：完整验收脚本，写出 `work/acceptance-result.json`。
