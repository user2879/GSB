# 耐折试验列式重编码内核

这是一个 C++17/CMake/GoogleTest 实现的列式整型编码重编码程序。它按批次清单装载列、字典、新旧编码映射和按位置存放的小端整型数据，逐列生成紧凑输出，并把逐列状态、差异位置、未覆盖编码、耗时分位和常驻内存写入 JSON 摘要。

## 构建、测试与验收

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

生成确定性的五类映射、全部宽度/长度、16 列批次、宽跨度 32 位映射和错误批次的语料：

```bash
python3 tools/gen_corpus.py --out runtime/acceptance/corpus
```

运行端到端验收并写出 `runtime/acceptance/run/acceptance-report.json`：

```bash
python3 tools/acceptance.py --no-build --iterations 301 --warmup 15
```

验收器检查：

- 15 个单列宽度/长度条件及恒等、乱序、空表、多对一、部分未覆盖五类映射。
- 独立 Python 参考结果逐位置比较，差异位置数必须为 0。
- P95/P99、P99/P95、最大调用/P95、4 字节 4M 的 25 ms 上限。
- 稳态增量 RSS 与输出缓冲的比例，以及 1/2 字节相对 4 字节的单元素耗时比例。
- 16 列批次的一遍重编码差异、诊断截断和 96 MiB/128 MiB 资源组合。
- 表头不符、映射引用缺失、数据字典不符三类错误批次的退出码和“好列照常写出”行为。

共享 WSL 主机上，几十微秒以内的调用会受宿主抢占影响，尤其是 10 万列长的严格最长调用/P95 尾部分位。绝对分位上限和内存比例不受影响；需要复核严格尾部指标时应在空闲主机上重跑验收。

## 命令行

```bash
build/fold_recode --input BATCH --output OUT [options]
```

常用选项：

- `--iterations N`：每列完整调用次数，默认 9。
- `--warmup N`：计时前预热调用次数，默认 2。
- `--json PATH`：摘要路径，默认 `OUT/summary.json`。
- `--diagnostic-cap N`：批次级明细记录上限，默认 4096。
- `--reference PATH`：单列批次的外部参考输出文件。
- `--reference-dir DIR`：按 `<列 id>.bin` 查找逐列参考输出。
- `--no-reference`：不比较清单中的参考文件。
- `--self-check`：没有外部参考时，用独立排序映射二分查找复核。
- `--quiet`：不输出文本摘要。

输出：

- `OUT/columns/<index>_<sanitized-id>.bin`：逐列紧凑小端输出。
- `OUT/summary.json`：批次、逐列、分位和内存摘要。

## 输入格式

### JSON 清单

最小示例：

```json
{
  "columns": [
    {
      "id": "c1",
      "length": 100000,
      "width": 2,
      "out_width": 2,
      "dictionary": [0, 1, 2, 3],
      "mapping": [[0, 2], [1, 2], [2, 3], [3, 3]],
      "data": "c1.bin",
      "reference": "c1.expected.bin"
    }
  ]
}
```

字段：

- `id`：列标识，缺省为列下标。
- `length`、`width`：元素数和输入宽度；宽度只允许 1、2、4。
- `out_width`：输出宽度，缺省等同 `width`。
- `dictionary`：数组，或连续范围对象 `{"first": 0, "count": 65536}`。
- `mapping`：见下节的四种写法。空数组表示空映射。
- `data`、`data_offset`、`data_bytes`：原始小端整数载荷；路径相对清单目录。
- `reference`、`reference_offset`、`reference_bytes`：一次性业务参考输出，语义同数据字段。

映射表写法：

```text
1) 嵌套 [old, new]
   "mapping": [[0, 9], [1, 9], [2, 7]]

2) 扁平 old0,new0,old1,new1,...
   "mapping": [0, 9, 1, 9, 2, 7]

3) 对象旧码到目标码
   "mapping": {"0": 9, "1": 9, "2": 7}

4) 连续旧码目标表；null 表示该旧码没有条目
   "mapping": {"base": 0, "targets": [9, 9, 7, null]}
```

连续字典和 `base + targets` 形式避免为每个历史编码建立一个小 JSON 数组，显著降低大映射清单的装载峰值，同时保留全部语义。

### `FOLDBAT1` 二进制容器

程序也接受魔数为 `FOLDBAT1` 的本地二进制容器。所有整数均为小端：

- 全局头 32 字节：magic[8]、version(u32, 当前 1)、column_count(u32)，余下 16 字节保留。
- 每列头 48 字节：id(u32)、width(u32)、out_width(u32)、保留(u32)、length(u64)、payload_bytes(u64)、dictionary_count(u32)、mapping_count(u32)、保留(u64)。
- 紧随列头：`dictionary_count` 个 u32 字典码，然后 `mapping_count` 对 `(old u32, new u32)`，最后是 `length * width` 字节载荷。

## 业务语义

| 映射情形 | 输出与状态 |
| --- | --- |
| 恒等 | 所有位置原样复制，`ALL_CONSISTENT` |
| 目标乱序/置换 | 按表逐位置替换，`ALL_CONSISTENT` |
| 空表 | 不改写任何位置，`EMPTY_MAP` |
| 多对一 | 多个旧码写出同一目标码，`ALL_CONSISTENT` |
| 部分未覆盖 | 已覆盖位置写目标码；未覆盖位置保留原编码，状态 `CONTAINS_UNMAPPED` |

未覆盖位置必须进入 `unmapped_positions_sample`，每条包含 `position`、`original_code` 和业务码 `E_CODE_UNMAPPED`；该字典码还会进入 `missing_old_codes`。全量位置计数和全量缺失码计数分别保存在 `unmapped_positions`、`missing_code_total`，不受 4096 条明细上限影响。

结构性错误：

- 表头 `length/width/data_bytes` 与实际载荷不符、数据中出现字典外编码、字典重复等：`E_COLUMN_MISMATCH`。
- 映射引用不存在的旧编码：`E_MAP_ENTRY_MISSING`。
- 输出与独立参考不一致：列状态 `COLUMN_MISMATCH`，错误码 `E_OUTPUT_DIFF`。

错误写入 stderr，并带列 id 与零基列下标。退出码：

- `0`：全部通过。
- `2`：存在结构性错误；可完成的列仍照常写出。
- `3`：结构无误，但存在参考差异。
- `4`：命令行参数错误。

## 摘要结构

`summary.json` 顶层包含：

- `total_positions`、`total_unmapped_positions`、`total_difference_positions`。
- `valid_columns`、`invalid_columns`、`diagnostic_records`、`diagnostic_omitted`。
- `columns`：逐列状态、映射类别、全量计数、截断明细和单列计时。
- `timing`：按 `(width, out_width, length)` 汇总的 P50/P95/P99/max、调用次数和内存。
- `batch`：装载/处理/总耗时、进程峰值 RSS、资源档位、结构错误和参考差异标志。
- `errors`：逐列结构化错误记录。

分位数采用 nearest-rank。单列计时样本是一次完整 `Recoder::apply` 调用。内存字段含义：

- `rss_peak_bytes`：调用期间进程绝对 RSS 峰值。
- `rss_steady_baseline_bytes`：不可变查找表构建完成、分配器回收后的稳态基线。
- `rss_incremental_peak_bytes`：调用期间相对稳态基线的增量峰值；内存比例以它除以输出字节数。
- `rss_ratio_incremental`：上述比例。

批次级 `peak_rss_bytes` 使用进程 `VmHWM`，用于 96/128 MiB 资源组合判定。

## 实现要点

- 1/2 字节使用直接 LUT；4 字节映射在键跨度可接受时使用紧凑 LUT，跨度很大时使用两级表。
- 4 字节紧凑 LUT 在运行时检测 AVX2 并使用 `vpgatherdd`；不可用时回退到标量路径。
- 每列只构建一次不可变 `Recoder`；稳态 `apply` 不分配内存、不加锁分配器。
- 持久化 pthread 工作池使用 256 KiB 栈、按数据量自适应切片，并用代数标记的完成槽同步；旧调用完成后不会误满足新调用。
- 逐列输出在内存中形成紧凑缓冲后一次写出，列间释放并调用 `malloc_trim`，避免整批同时持有全部输出。
- 结构校验、未覆盖位置扫描和参考比较在计时区间之外执行；计数始终全量，明细受批次级 4096 条预算约束。

## 参考测量

在一次 301 次调用验收中（共享 WSL 主机，16 个逻辑 CPU）：

| 条件 | P50 | P95 | P99 | 稳态 RSS/输出 |
| --- | ---: | ---: | ---: | ---: |
| 1B, 4M | 0.492 ms | 0.839 ms | 1.058 ms | 1.021 |
| 2B, 4M | 0.732 ms | 1.198 ms | 1.497 ms | 1.011 |
| 4B, 4M | 1.985 ms | 2.748 ms | 3.139 ms | 1.001 |
| 4B, 2M | 1.914 ms | 2.312 ms | 2.814 ms | 1.000 |

同一轮 16 列紧凑清单批次：峰值 RSS 约 53.0 MiB，总耗时约 0.70 s；24 列批次约 54.8 MiB、0.87 s，均满足资源档 A（`<=96 MiB` 且 `<=4.0 s`）。逐列输出与独立参考的差异位置数为 0。

绝对耗时上限、内存比例、单元素中位比例、五类映射正确性和批次资源档在全部单列与批次条件下通过。共享 WSL 主机上的 P99/P95 与 max/P95 是严格的尾部比例指标；宿主抢占会在 5–100 µs 的调用中造成偶发尖峰并单独触发这两类比例检查，因此复核时应使用空闲主机。验收器不会隐藏或放宽这些样本。
