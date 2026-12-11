# `MYCOBATCH/1` 输入格式与结果格式

所有整数均为小端序。文件由 32 字节文件头和若干连续记录组成。记录之间没有
填充、对齐或终止标记；解码器只依据长度字段前进，因此任意字节边界都可以
暂停和续接。

## 文件头（32 字节）

| 偏移 | 长度 | 类型 | 字段 | 约束 |
|---:|---:|---|---|---|
| 0 | 8 | bytes | magic | ASCII `MYCOBAT1` |
| 8 | 4 | u32 | version | `1` |
| 12 | 4 | u32 | header_bytes | `32` |
| 16 | 8 | u64 | flags | `0` |
| 24 | 8 | u64 | declared_records | 记录数；`UINT64_MAX` 表示未知 |

空文件在 API 中可作为零记录批处理；包含文件头但零记录也是合法批次。文件头
之后若还有字节，必须能完整解析为记录。

## 记录头（80 字节）

| 偏移 | 长度 | 类型 | 字段 | 说明 |
|---:|---:|---|---|---|
| 0 | 4 | u32 | magic | `0x3143524D`，字节为 `MRC1` |
| 4 | 2 | u16 | version | `1` |
| 6 | 2 | u16 | header_bytes | `80` |
| 8 | 8 | u64 | payload_bytes | 本记录头之后的总字节数 |
| 16 | 8 | u64 | sequence | 输入序号，原样回显 |
| 24 | 4 | u32 | width | 图宽 |
| 28 | 4 | u32 | height | 图高 |
| 32 | 4 | u32 | region_count | 最大有效分区编号 |
| 36 | 4 | u32 | min_samples | 判定所需最小有效像素数 |
| 40 | 4 | u32 | metric | `0` entropy、`1` spread、`2` collision、`3` variance、`4` range |
| 44 | 4 | u32 | threshold_ppm | 复检阈值，百万分之一 |
| 48 | 4 | u32 | gray_bytes | 灰度数组字节数 |
| 52 | 4 | u32 | mask_bytes | 掩码数组字节数 |
| 56 | 4 | u32 | flags | `0` |
| 60 | 4 | u32 | reserved | `0` |
| 64 | 2 | u16 | shed_len | 棚号字节数 |
| 66 | 2 | u16 | batch_len | 批号字节数 |
| 68 | 2 | u16 | image_len | 图号字节数 |
| 70 | 2 | u16 | reserved | `0` |
| 72 | 8 | u64 | reserved | `0` |

记录头之后依次紧密存放：

1. `shed_id`：`shed_len` 字节；
2. `batch_id`：`batch_len` 字节；
3. `image_id`：`image_len` 字节；
4. `gray`：`gray_bytes` 字节，行主序；
5. `mask`：`mask_bytes` 字节，行主序，与灰度逐像素对应。

必须满足：

```text
payload_bytes = shed_len + batch_len + image_len + gray_bytes + mask_bytes
```

违反该恒等式属于帧损坏，流式解码器报 `ParseError` 并停止。相反，
`width*height != gray_bytes` 或 `width*height != mask_bytes` 是**业务级
不可判记录**：帧仍可完整读出，分析器输出 `length_mismatch`，不会越界读取。

## 掩码与分区语义

- `mask[i] == 0`：背景像素；
- `1 <= mask[i] <= region_count`：有效分区编号；
- `mask[i] > region_count`：越界分区编号。

同一分区编号可在图中任意多个不连续位置出现。分析器先把这些位置的全部灰度
计数累加到同一个 256 桶直方图，再输出分区结果。一个有效分区即使只有一个
像素也会出现；若该像素数小于 `min_samples`，其分布仍完整输出，同时标记为
`insufficient_samples`。

灰度与掩码长度在格式层允许独立声明，以支持显式识别长度不匹配语料；正常语料
应严格为 `width*height`。

## 指标定义

设分区有效像素数为 `n`，`c_g` 为灰度 `g` 的计数。

| `metric` | 名称 | 归一化异常度 |
|---:|---|---|
| 0 | entropy | `-sum(c_g/n * log2(c_g/n)) / 8` |
| 1 | spread | `1 - max_g(c_g)/n` |
| 2 | collision | `1 - sum((c_g/n)^2)` |
| 3 | variance | 灰度总体方差除以 `16384` |
| 4 | range | `(max_present_gray - min_present_gray)/255` |

结果限制在 `[0,1]`。`anomaly_ppm = min(1_000_000,
floor(anomaly*1_000_000 + 0.5))`；`recheck = anomaly_ppm >=
threshold_ppm`。`n == 0` 时异常度为 0，但该分区不会作为有效分区出现。

## `regions.jsonl`

每个有效分区一行，JSON 对象字段如下：

- `type`：`"region"`；
- `shed`、`batch`、`image`：输入标识；
- `sequence`、`width`、`height`、`region`；
- `effective_pixels`、`region_count`、`min_samples`；
- `metric`、`threshold_ppm`；
- `anomaly`、`anomaly_ppm`；
- `judgeable`：`true` 或 `false`；
- `decision`：`recheck`、`clear` 或 `unjudgeable`；
- `reason`：`none` 或不可判原因；
- `counts`：长度为 256 的十进制整数数组，顺序固定为灰度 0..255。

行序与输入记录顺序、分区编号升序一致。跨送达边界时该文件逐字节相同。

## TSV 与摘要

- `recheck.tsv`：所有 `judgeable=true` 分区，按棚号升序、异常度降序排列；
- `daily_recheck.tsv`：仅 `decision=recheck`，排序规则相同；
- `recheck_grouped.tsv`：所有可判分区，按棚号、批次、异常度降序归集；
- `unjudgeable.tsv`：固定最多 64 行，按图号、分区编号、原因排序，末行为
  `# truncated <数量>`；
- `summary.json`：计数恒等式、哈希、耗时与 RSS。`distribution_hash_hex`、
  `recheck_hash_hex`、`invalid_hash_hex` 可用于跨切块或跨批比较。

`invalid_records_total` 包含图像级不可判、有效像素不足和越界分区编号；
`partitions_unjudgeable` 只统计分区级不可判。图像级不可判另由
`image_level_invalid_records` 与 `image_records_unjudgeable` 统计，并满足
`invalid_records_total = partitions_unjudgeable +
image_level_invalid_records`。

## C++ 写出示例

```cpp
#include "mycology/engine.h"

mycology::BatchWriter writer("batch.gsb", record_count);
mycology::ImageInput image;
image.shed_id = "SHED-001";
image.batch_id = "BATCH-001";
image.image_id = "IMG-000001";
image.width = 64;
image.height = 64;
image.policy.region_count = 8;
image.policy.min_samples = 16;
image.policy.threshold_ppm = 620000;
image.policy.metric = mycology::Metric::Entropy;
image.gray = gray_bytes;
image.mask = mask_bytes;
writer.append(image);
writer.close();
```

`BatchStreamDecoder::feed` 可接受任意长度的非空字节块；`ImageInput` 中的
字符串与像素视图只在本次 `on_image` 回调期间有效，需要保留时应复制。
