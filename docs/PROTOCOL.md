# SpecimenField/1 协议与判定口径

本文定义工程使用的入站文本批次格式、UTF-8 判定、边界状态、结果编码和查询语义。实现位于 `include/specfmt`、`src/utf8.cpp`、`src/engine.cpp` 和 `src/format.cpp`。

## 1. 批次组成

一次校验由 1 个或多个输入文件首尾相接组成：

- 显式命令行输入按出现顺序连接。
- 目录输入展开为普通文件后按路径字典序连接。
- 文件边界不是记录边界，也不是字段边界。任何记录、长度字段、字段标识或 UTF-8 序列都可以横跨两个文件。

规范生成器把累计输入保存在 8 至 24 个文件中，单文件 16 MiB 至 128 MiB；读取器本身不依赖这个分档。

## 2. 记录与字段帧

一条完整记录由四个连续字段帧组成。帧不另外带记录头。

```text
+----------------------+-----------+---------------------------+
| total_length (4 byte)| tag (1 B) | text body (total_length-5)|
+----------------------+-----------+---------------------------+
```

- `total_length`：默认 4 字节大端无符号整数，包含自身 4 字节和标签 1 字节。
- `tag`：默认数字 `1..4`。
- `body`：该字段的原始声明字节，不做 BOM 剥离或规范化。

字段标识与业务字段：

| 标签 | 英文名 | 中文名 |
|---:|---|---|
| 1 | `species` | 物种名 |
| 2 | `locality` | 产地 |
| 3 | `notes` | 备注 |
| 4 | `collector` | 采集人 |

规范顺序为四帧依次出现。重复标签或未知标签属于格式错误，校验进程返回失败，而不是生成一条字段判定。

## 3. 流式状态

读取器维护以下状态，因此输入可按任意字节区间送达：

- 当前字段声明的长度；
- 当前字段已接收字节数；
- 当前 UTF-8 序列已经收到的续字节数；
- 当前序列首字节在字段内的偏移；
- 当前记录已经完整结束的字段集合。

切点落在长度字段、标签、字段正文或某个多字节序列中间时，状态不会重置。字段结论始终绑定到该帧开始记录和帧的声明长度，不会顺延到下一记录。

## 4. 字段内偏移

字段偏移是相对字段正文起点的 0-based 字节偏移：

```text
body[0], body[1], ...
```

不是档案偏移、文件偏移或记录偏移。判定只保留首个非法序列；后续内容不再改变该字段的类别或偏移。

例如：

```text
body = "ab" + E1 80 41
category = invalid_continuation
offset = 2
```

非法续字节的偏移指向该序列首字节，而不是指向坏续字节本身。

## 5. UTF-8 类别

| 数值 | 名称 | 触发条件示例 |
|---:|---|---|
| 0 | `none` | 无非法序列 |
| 1 | `truncated` | 字段结束时仍有未完成的多字节序列 |
| 2 | `overlong` | `C0 AF`、`E0 80 AF`、`F0 80 80 AF` |
| 3 | `surrogate` | `ED A0 80` 等 UTF-16 代理区码点 |
| 4 | `orphan_continuation` | 序列起点遇到 `80..BF` |
| 5 | `invalid_continuation` | 合法首字节后出现非 `80..BF` 字节 |
| 6 | `invalid_lead` | `F8..FF` 等未定义首字节 |
| 7 | `out_of_range` | `F4 90 80 80`、`F5..F7` 开头的编码 |

判定顺序保持首个错误优先。例如一个过长编码的首字节 `C0` 直接判为 `overlong`，不会先判成一般非法首字节。

## 6. 字段边界状态

边界状态与非法类别是两个正交维度。合法空字段的类别为 `none`，边界为 `empty`，不是截断。

| 名称 | 条件 | verdict |
|---|---|---|
| `normal` | 非空、非单字节、非 BOM 的已结束字段 | `valid` 或 `invalid` |
| `empty` | 声明长度 0 | `valid` |
| `single_byte` | 声明长度 1 | 按该字节判定 |
| `bom_prefixed` | 正文以 `EF BB BF` 开头 | 按字节判定，BOM 本身合法 |
| `partial` | EOF 时字段正文已送达但未达到声明长度 | `unfinished` |
| `missing` | EOF 时该记录中的字段尚未开始 | `unfinished` |

单字节状态不强制合法：单字节 `80` 的 verdict 为 `invalid`、category 为 `orphan_continuation`、boundary 仍为 `single_byte`。

BOM 是正文的一部分。以 BOM 开头的字段若后续出现非法序列，boundary 仍为 `bom_prefixed`，category 和 offset 指向 BOM 之后的实际首错位置。

## 7. 记录状态和业务状态

| 记录状态 | 条件 |
|---|---|
| `complete` | 四个字段帧全部结束 |
| `unfinished_tail` | 整批结束时仍有未完成字段、缺失字段或未完成记录头 |

`unfinished_tail` 只能出现在整个累计档案末尾。之前已经完整结束的记录都生成结论。

查询 JSON 中的业务状态映射：

| 记录状态 | `business_state` | `indexable` |
|---|---|---|
| `complete` 且四字段均有效 | `indexable` | `true` |
| `complete` 但存在非法字段 | `rejected` | `false` |
| `unfinished_tail` | `unfinished_draft` | `false` |

空字段可作为合法空值参与后续查询；`unfinished_draft` 不得被当成空记录入库。

EOF 边界情形：

- 最终字段正文部分送达：该字段 `unfinished/partial`，其余缺失字段 `unfinished/missing`。
- 最终记录只到达部分帧头：记录 `unfinished_tail`，四个字段均为 `unfinished/missing`。
- 最终记录恰好少两个或三个完整帧：已到达字段给出完整结论，剩余字段为 `unfinished/missing`。

## 8. `compact-v2` 结果流

`records.bin`：

```text
32-byte header
one variable-length compact record per global record
```

每条记录：

```text
control byte:
  bit 0       status
  bits 1..3   complete field count
  bits 4..7   missing field mask
4 x field metadata byte:
  bits 0..1   verdict (invalid=0, valid=1, unfinished=2)
  bits 2..4   boundary
  bits 5..7   category
4 x varint field length
one varint offset for each invalid field
```

全局记录号、批次号和批次内记录号不存入每行，而由结果流顺序和 `batches.tsv` 重建，避免逐行 64 字节写放大。字段正文不保存。

`record_index.bin` 每 4096 条保存一次 `records.bin` 偏移和对应 0-based 全局记录号。查询最多解码一个索引区间的摘要。

## 9. 批次和类别统计

`batch_id` 是本次输入展开顺序的 0-based 编号。`batch_name` 为输入文件名。

`category_counts.tsv` 每批每类别一行：

```text
batch_id  batch_name  category  category_zh  count
          sample1_record_no sample1_field_id sample1_field_name sample1_field_offset
          ... up to sample3
```

约束：

- 记录号为 1-based 批次内记录号。
- 字段标识为 1..4。
- 偏移为 0-based 字段内偏移。
- 每批类别条数之和等于该批 `invalid_fields`。
- 每个代表位置必须在该记录该字段真实属于该类别，并使用真实首错偏移。

## 10. 查询和导出

`query --batch NAME --record N`：

- `NAME` 匹配 `batches.tsv` 的 `batch_name`。
- `N` 为 1-based 批次内记录号。
- 输出 JSON，包含四字段 verdict、boundary、category、field-internal offset、length、empty/indexable 标志和记录业务状态。

`export` 输出相同结果流的 TSV 或 JSONL 视图；`verify` 直接比较实际结果流与独立期望结果流中的记录状态、四字段 verdict/boundary/category/length/offset。`--ignore-batch` 用于输入被任意切片后全局顺序不变、但批次编号改变的核对。

## 11. 兼容封装开关

以下参数只改变帧解析，不改变业务判定：

| 参数 | 默认 | 可选 |
|---|---|---|
| `--endian` | `be` | `le` |
| `--length-mode` | `total` | `body` |
| `--tag-mode` | `numeric` | `ascii`，接受 `S/L/N/C` |
| `--max-frame` | 512 MiB | 自定义上限 |
| `--chunk-size` | 4 MiB | 读取回退路径块大小 |

## 12. 资源与性能口径

- 输入使用三缓冲流水线：一个读取线程顺序读入 `--chunk-size` 大小的块，解析线程按同一顺序消费；累计档案不整体驻留内存。
- 输入按顺序单遍扫描，不预计算字段正文校验和，不跳过字段判定。
- 合法 ASCII 使用 64-bit 字快速跳过；连续三字节 UTF-8 字符使用 SSE2 五字符块检查；失败或受约束序列回退标量状态机。
- 结果写入使用固定缓冲，默认不物化 `rejects.tsv`。
- 默认 `--chunk-size` 为 4 MiB，三个输入槽合计约 12 MiB；输出缓冲和索引另有少量常量开销。
- 为守住资源外沿，内部单槽上限为 16 MiB；更大的 `--chunk-size` 会按 16 MiB 切片，字段判定和偏移口径不变。
- 峰值 RSS 从 `/proc/self/status` 的 `VmHWM` 读取。
- 端到端耗时从校验入口计到结果文件关闭、批次表和类别统计写出；吞吐按输入 MiB 除以该耗时计算。
- 单批时延从进程提交开始，到该单批的结果目录可查询为止，按墙钟时间测量。
- 验收脚本在每个计时负载前生成对应语料并执行 `os.sync()`，使计时不包含语料生成阶段的脏页回写。
