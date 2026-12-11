# 实现与资源设计

## 处理链

```text
文件/内存字节
  -> BatchStreamDecoder（逐字节状态机、记录级零拷贝或单记录缓存）
  -> ImageAnalyzer（校验、分片合并、256 桶直方图）
  -> ResultWriter（逐分区分布流式输出、复检/不可判归集）
  -> recheck.tsv / daily_recheck.tsv / summary.json
```

`BatchStreamDecoder` 在文件头、记录头和记录载荷三个状态间切换。若一条记录
的载荷完整落在当前 `feed` 缓冲区，就直接把指针和长度交给分析器，避免复制；
只有跨边界的记录才把剩余字节复制到一条记录大小的缓冲中。因此切块大小只
影响内存拷贝路径，不影响逻辑结果。

## 分片合并与边界语义

掩码是 `uint8_t`，有效编号空间为 `1..255`。单图分析器保留固定的
`257 x Histogram` 工作区。每张图开始时只清理上一张图实际触达过的分区，
随后一遍扫描：

```text
if mask[i] != 0:
    if mask[i] <= region_count: hist[mask[i]][gray[i]] += 1
    else: out_of_range_ids.insert(mask[i])
```

扫描结束后按分区编号升序输出。因此同一分区的任意数量碎片天然合并，单像素
分区也不会丢失。图像级长度错误在任何像素访问之前被拒绝，避免越界。

## 判定与排序

指标完全由整数计数确定。默认归一化 Shannon 熵把平坦单桶分布映射为 0，
把 256 桶均匀分布映射为 1。异常度先转成整数 ppm，再用
`anomaly_ppm >= threshold_ppm` 判定，避免不同机器上的浮点比较造成边界翻转。

复检条目只保存紧凑的标识索引、分区号、ppm、异常度、阈值和决策。排序规则：

1. `recheck.tsv` / `daily_recheck.tsv`：棚号升序、异常度降序、批号升序、
   图号升序、分区号升序；
2. `recheck_grouped.tsv`：棚号升序、批号升序、异常度降序、图号升序、
   分区号升序。

同一棚号内的相邻条目异常度不可能上升。字符串通过批内池化避免为每个分区
重复保存棚号、批号和图号。

## 不可判记录与固定截断

不可判来源分为三层：

1. 图像级：尺寸为 0、尺寸乘积溢出、灰度/掩码长度不符、全背景且无越界编号；
2. 分区级：有效像素少于 `min_samples`；
3. 编号级：每个不同的越界非零编号各记一条。

分区级不可判仍输出完整分布。所有不可判事件都计入总数。明细排序为
`图号、分区号、原因、棚号、批号、序列`，只保留前 64 条；实现使用容量 64 的
最大堆，因此即使一批出现大量坏编号，额外内存也固定。摘要给出保留数、
截断数，TSV 末行再次给出截断数。

## 内存控制

- 分析器固定直方图区：约 0.5 MiB；
- 单条解码载荷上限默认 64 MiB，实际 512x512 灰度+掩码仅约 0.5 MiB；
- 复检条目为紧凑结构，不保存 256 桶直方图副本；
- 逐分区分布直接写入带 1 MiB 缓冲的输出文件；
- 不可判明细固定最多 64 条；
- 4 MiB 级读取使用当前/下一块两个缓冲，约 8 MiB；
- 64 MiB 级读取使用 mmap，按块 `MADV_DONTNEED`，峰值由访问窗口而非文件
  总大小决定。

批结束时输出对象、字符串池、排序表和缓冲析构，随后调用
`malloc_trim(0)` 释放分配器保留页。`BatchProcessor` 本身不保存图号、评分或
分布；重复处理同一图片得到相同哈希，先处理其他批次也不会改变它。

## I/O 调度

默认读取策略按送达边界选择：

- 小于 1 MiB：同步 `pread`，避免为逐字节诊断切块创建线程；
- 1–16 MiB：双缓冲，由一个异步 `pread` 预取下一块，同时处理当前块；
- 32 MiB 及以上：顺序 mmap，避免用户态复制，块结束后丢弃页表；
- 16–32 MiB：同步 `pread` 的保守区间。

`--io-mode read|mmap` 可覆盖默认策略。所有路径都把同一批逻辑记录交给同一个
解码器，输出哈希与表内容不受策略影响。

## 确定性哈希

`distribution_hash` 使用 FNV-1a 64，依次覆盖每条分区结果的标识、序号、尺寸、
策略、有效像素、可判/决策/原因和 256 个计数。`recheck_hash` 在排序后覆盖
棚号、批号、图号、分区、ppm、判定、阈值和指标。`invalid_hash` 按解码回调
顺序覆盖全部不可判事件，不受 64 条输出截断影响。

## 验收映射

- 分布与分片合并：`Analyzer.MergesFragmentedRegionsExactly` 及 NumPy 校验器；
- 平坦、单像素、低样本：`Analyzer.FlatAndSinglePixelRegionsRemainExplicit`；
- 长度不符、全背景：`Analyzer.ReportsLengthMismatchAndBackgroundAsImageLevelInvalid`；
- 越界编号与有效碎片共存：`Analyzer.OutOfRangeIdsDoNotHideValidFragments`；
- 任意字节切块：`Decoder.ArbitraryByteBoundariesYieldIdenticalRecords`，
  `Pipeline.ChunkBoundariesDoNotChangeAnyLogicalOutput`；
- 固定截断：`Pipeline.InvalidDetailsAreCountedButOutputIsTruncated`；
- 排序：`Pipeline.RecheckFileIsScoreOrderedInsideEachShed`；
- 跨批无残留：`Pipeline.AnalyzerScratchAndProcessorDoNotLeakBetweenBatches`；
- 单图与单张 64x64：`Pipeline.SingleImageAndSingle64By64BatchWork`；
- 4000 张耗时/RSS：`tools/acceptance.py` 的两个边界档。
