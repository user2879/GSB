# 食用菌菌盖灰度分布批处理内核

本仓库实现一个可在 Linux/WSL 本机单进程运行的分区灰度分布内核：流式读取
菌盖灰度图与区域掩码，把同一分区被掩码切成多个细碎小片的计数合并为完整的
256 级分布，计算纹理异常度、复检判定和按菇棚归集的当日清单。

实现状态：已完成。`ctest` 12 项通过；`tools/acceptance.py` 在 4000 张
512×512、每图 24 个分区的压力批上实测：

- 4 MiB 送达边界：最近一次 5.32 s，峰值 RSS 21 MiB；
- 64 MiB 送达边界：最近一次 4.59 s，峰值 RSS 75 MiB；
- 两种边界的分布、判定、清单与 SHA-256 全部一致；
- 独立 NumPy 口径复核分布、判定、排序和不可判计数零差异。

具体机器与当次读数记录在 `work/acceptance-result.json`。

## 构建与快速使用

环境：Linux（WSL Ubuntu 22.04 验证）、C++17、CMake 3.16+、GoogleTest；
独立校验器需要 Python 3 与 NumPy。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure

# 生成含正常图、全背景、平坦分区、单像素分区、低样本、越界编号、
# 灰度/掩码长度不匹配和超过 64 条不可判明细的样例批次
build/myco_batch make work/smoke.gsb \
  --images 6 --side 64 --regions 8 --sheds 3 --batches 2 --edge-cases

# 按 37 字节边界送入，输出完整逐分区分布与复检清单
build/myco_batch analyze work/smoke.gsb --out work/smoke-out --chunk-size 37

# 用不链接 C++ 实现的 NumPy 口径重新解码、统计并逐项核对
python3 tools/verify_batch.py work/smoke.gsb --out work/smoke-out

# 完整验收：单元测试、边界样例、切块一致性、跨批复用、4000 张压力批
tools/run_acceptance.sh
```

`make` 的 `--side`、`--side-min/--side-max`、`--regions`、`--min-samples`、
`--threshold`、`--metric` 可控制生成语料。`analyze` 的 `--chunk-size`
控制字节送达边界，`--repeat N` 在同一进程连续处理同一批 N 次，
`--out-base DIR` 与多个输入参数可在同一进程顺序处理多批。`--io-mode read`
或 `mmap` 可固定底层读取方式；默认对 1–16 MiB 边界使用双缓冲异步 `pread`，
对不小于 32 MiB 的边界使用顺序 `mmap`，以保证低内存与低耗时同时成立。

## 判定口径

对每个有效分区，先将该分区所有细碎小片的灰度计数相加，得到
`counts[0..255]`，再按记录携带的策略计算异常度。默认指标为归一化 Shannon
熵：

```text
p_g = counts[g] / effective_pixels
anomaly = -sum_g p_g * log2(p_g) / 8          (0*log2(0) = 0)
anomaly_ppm = round(anomaly * 1_000_000)
recheck = anomaly_ppm >= threshold_ppm
```

平坦单灰度分区得 0；256 个灰度等量分布得 1；高纹理宽分布得分高。判定条件
为闭区间 `>=`。每条输入记录自带 `region_count`、`min_samples`、`metric` 和
`threshold_ppm`，因此可完全按栽培组同一版本的独立口径导出语料。内核还支持
`spread`、`collision`、`variance`、`range` 四种确定性备选指标，见
`include/mycology/engine.h`。

掩码语义：`0` 为背景，`1..region_count` 为有效分区；处于该范围外的非零
编号按“分区编号越界”逐编号记为不可判。有效像素少于 `min_samples` 的分区
仍输出完整分布，但显式标为 `insufficient_samples`，不静默省略。

## 输出

`analyze` 在输出目录生成：

- `regions.jsonl`：逐图逐分区的 `counts[256]`、有效像素数、异常度、
  阈值、判定和原因；这是完整分布的可读主产物。
- `recheck.tsv`：全部可判分区，按 `shed_id` 后异常度降序排列；同分行再按
  批次、图号、分区编号稳定决胜。总数据行数等于可判分区总数。
- `daily_recheck.tsv`：只保留 `decision=recheck` 的当日进棚清单，排序同上。
- `recheck_grouped.tsv`：内容同 `recheck.tsv`，但按菇棚、批次连续归集，
  便于按批次审计。
- `unjudgeable.tsv`：不可判明细，固定最多 64 行，按图号、分区编号、原因
  排序；末行 `# truncated N` 给出被截断数量。
- `summary.json`：图记录数、分区记录数、可判/不可判计数、复检计数、
  三组确定性哈希、端到端耗时、峰值/当前 RSS 与切块大小。

计数恒等式同时写入摘要：

```text
image_records_judgeable + image_records_unjudgeable = image_records
partitions_judgeable + partitions_unjudgeable = partition_records_total
invalid_details_written + invalid_details_truncated = invalid_records_total
```

其中 `partitions_unjudgeable = partitions_insufficient +
partitions_out_of_range`，且 `invalid_records_total =
partitions_unjudgeable + image_level_invalid_records`。图像级损坏（尺寸非法、
长度不匹配、全背景）另有 `image_records_unjudgeable` 与 `unjudgeable.tsv`
中的 `region=0` 明细。

完整二进制输入格式见 `docs/FORMAT.md`，实现与资源设计见
`docs/DESIGN.md`。

## 一致性、内存与状态

- 解码器是逐字节状态机；图头、字符串、灰度数组和掩码数组都可跨任意送达
  边界。整条记录落在当前缓冲时走零拷贝路径，跨边界时只缓存这一条记录。
- 分布哈希覆盖棚号、批号、图号、序列、尺寸、分区策略、256 个计数和判定；
  同样逻辑输入在任意切块下哈希相同，输出表逐字节相同。
- 直方图按“上一张图触达的分区”清理，不按声明的全部分区清零；单图暂存与
  单条解码缓冲有固定上限。不可判明细用固定大小堆只保留排序后的前 64 条。
- 每批的分析器、字符串池、排序表和输出缓冲在批结束时销毁；`BatchProcessor`
  不保存图号、评分或分布，连续处理多批不会继承上一批可变状态。
- 4 MiB 级边界使用两个缓冲的异步 `pread` 重叠 I/O 与计算；64 MiB 级边界
  使用顺序 mmap 并在块后 `MADV_DONTNEED`，两者均显著低于 96 MiB。

## 目录

- `include/mycology/engine.h`：单图分析、指标、流式解码与批次写出接口。
- `include/mycology/pipeline.h`：可复用批处理器与批次摘要。
- `src/image_analyzer.cpp`：分区合并、样本量与越界处理。
- `src/metric.cpp`：确定性异常度与 ppm 判定。
- `src/batch_format.cpp`：`MYCOBATCH/1` 流式格式和跨边界状态机。
- `src/pipeline.cpp`：输出归集、排序、截断、哈希、RSS 与 I/O 调度。
- `src/main.cpp`：`make` / `analyze` / `inspect` CLI 与确定性语料生成器。
- `tests/test_engine.cpp`：GoogleTest 单元与端到端测试。
- `tools/verify_batch.py`：不链接 C++ 实现的 NumPy 独立口径校验器。
- `tools/acceptance.py`：逐条验收脚本，写出 `work/acceptance-result.json`。
