# 输入、状态与输出协议

## 1. 批次指令

批次是 UTF-8/ASCII 文本。空行和以 `#` 开头的行被忽略。可选的通道声明行：

```text
# channels=16
# channel_count = 16
```

声明后，通道编号必须在 `[0, channels)`。没有声明时，通道数推断为 `max(channel)+1`；此时未在批次中出现过的通道被视为不存在。

每条指令占一行，空白分隔：

```text
channel tag timeout [payload_length] payload_hex
```

- `channel`：`0..255`，业务负载通常为 8 至 64 个通道。
- `tag`：无符号 64 位指令标签序号；回查要求批次内唯一。
- `timeout`：无符号 16 位超时档位，原样记录；没有额外超时事件时不影响最终状态。
- `payload_length`：可选十进制字节数。给出时必须与 `payload_hex` 的实际长度一致。
- `payload_hex`：每字节两个十六进制数字；空指令体写 `-`。主负载范围是 4 至 64 B，边界记录允许 0 B 和 1 B。

示例：

```text
3	900	7	0	-
3	901	7	1	af
3	902	7	4	deadbeef
3	903	7	4	deadbeef
```

第三条和第四条是连续重复指令，仍分别登记、分别输出，不做去重。

指令的“到达序号/登记序号”是去掉空行、注释和声明行后的 1-based 数据行序号。分块只影响读取边界，不改变完成拼接后的数据行序号。

## 2. 中止通知

三列形式：

```text
channel target_order truncate_pos
```

四列形式的第一列是通知到达顺序，用于同一通道多条通知的确定性裁决：

```text
announce_seq channel target_order truncate_pos
```

也支持键值行：

```text
channel=3 target_order=901 truncate_pos=2 announce_seq=7
channel=3 target_tag=901 truncate_pos=2
```

字段别名：

- 目标指令：`target_order`、`order`、`arrive_seq`、`arrival_seq`、`instruction_seq`、`target`。
- 目标标签：`target_tag`、`tag`、`label`。
- 通知顺序：`announce_seq`、`notify_seq`、`notification_seq`。
- 截断位置：`truncate`、`truncate_pos`、`truncate_position`、`cut`、`cut_pos`、`offset`、`pos`。

截断位置是目标指令**指令体内已消费的字节数**，有效范围是 `0..payload_length`。`0` 表示第一个字节前中止，`payload_length` 表示指令体已全部经过但指令未完成。结果中的 `truncate_pos` 与通知给出的数字完全相同。

若没有给出截断位置，或值写成 `-`、`null`、`missing`，通知分类为 `TRUNCATE_POSITION_MISSING`。

### 通知裁决

1. 通道不在声明范围或从未出现：`UNKNOWN_CHANNEL`。
2. 目标序号不存在或目标标签无法反查：`TARGET_NOT_FOUND`。
3. 目标序号对应的实际通道不是通知通道：`TARGET_ORDER_ON_OTHER_CHANNEL`。
4. 没有截断位置：`TRUNCATE_POSITION_MISSING`。
5. 截断位置大于目标指令体长度：`TRUNCATE_POSITION_OUT_OF_RANGE`。
6. 该通道尚无有效通知：`APPLIED`。
7. 该通道已有更早到达的有效通知：`SUPERSEDED`。

同一通道按 `(announce_seq, 源文件内顺序)` 排序；第一条有效通知生效。无效通知被显式分类并忽略，后续有效通知仍可生效。无效通知不会影响任何通道状态。

## 3. 状态迁移

对已生效截断点 `(target_order, truncate_pos)`：

| 同通道指令位置 | 最终状态 | 截断位置 |
|---|---|---|
| `order < target_order` | `completed` | 空 |
| `order == target_order` | `aborted` | 通知给出的 `truncate_pos` |
| `order > target_order` | `not_started` | 空 |

没有生效通知的通道全部为 `completed`。通知只查表作用于其所属通道，因此其他通道与“没有通知时”的口径相同。

每条输入指令都恰好输出一行，不允许遗漏。`not_started` 是残留未启动计数，而不是从结果中消失。

## 4. 输出文件

### `results.tsv`

```text
order	tag	channel	timeout	payload_bytes	status	truncate_pos
5	104	0	1	4	aborted	2
```

`truncate_pos` 为 `-` 表示未涉及截断。行按全局登记顺序输出。

### `channels.tsv`

```text
channel	completed	aborted	not_started	total
0	2	1	1	4
```

只列出声明/推断出的通道。三个状态计数之和必须等于该通道逐条结果汇总。

### `aborts.tsv`

```text
notice_index	source_line	announce_seq	channel	target_order	target_tag	truncate_pos	outcome	target_payload_bytes
0	2	1	0	5	-	2	APPLIED	4
```

所有可解析通知都有一行。`target_tag` 仅在通知使用标签时保留。

### `summary.json`

包含全局 `completed`、`aborted`、`not_started`、通知数、有效/无效通知数、标签范围和有效截断点。它是业务核对和值守报告的入口。

### `COMPLETE`

原子发布标记。finalize 先写同父目录下的临时目录，全部成功后才改名为目标目录。目标目录已经带有 `COMPLETE` 时，再次 finalize 返回 `already_finalized`，不会重写任何结果，因此已交付结论不会在后续分块到达后变化。

成功发布后，对应 spool 会写入 `SEALED` 标记。此后继续向该 spool stage 新字节段或通知会显式失败，避免已交付快照与后来数据发生静默分叉；新批次应使用新的 spool。

## 5. 标签回查

```bash
build/gsbk query --out snapshot --tag 104
```

已登记：

```json
{"tag":104,"registered":true,"order":5,"channel":0,"status":"aborted","truncate_pos":2}
```

越界/未知：

```json
{"tag":500,"registered":false,"conclusion":"NOT_REGISTERED"}
```

查询使用精确 64 位标签匹配，不做取模、截断或数组越界回绕。稠密连续标签使用仿射映射；其他唯一样本按稳定 64 位哈希分到 256 个磁盘桶，每桶独立排序后写入固定宽度索引。查询只在该标签所属桶内二分，不把整个索引装入内存。
