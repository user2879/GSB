# stageflow 线协议与业务口径

## 1. 报文包

遥测流由首尾相连的 `SFT1` 报文包构成。整数均为小端。单包总长不得超过 `262144` 字节，即 256 KiB。

| 偏移 | 长度 | 字段 | 说明 |
| ---: | ---: | --- | --- |
| 0 | 4 | `magic` | ASCII `SFT1` |
| 4 | 1 | `version` | 必须为 `1` |
| 5 | 1 | `flags` | 当前保留为 0 |
| 6 | 2 | `header_size` | 必须为 `48` |
| 8 | 4 | `packet_size` | 包头加载荷的总字节数，`48..262144` |
| 12 | 8 | `stage_id` | 飞行阶段标识 |
| 20 | 2 | `segment_seq` | 段落序号，`1..segment_count` |
| 22 | 2 | `segment_count` | 本阶段总段数，`1..24` |
| 24 | 8 | `capture_time_ns` | 该段采集时刻，纳秒 |
| 32 | 4 | `payload_size` | `packet_size - 48` |
| 36 | 4 | `payload_crc32` | 载荷 CRC32（IEEE，反射多项式 `0xEDB88320`） |
| 40 | 8 | `packet_ordinal` | 生成序号，整流不依赖此字段 |
| 48 | N | `payload` | 阶段逻辑流的第 `segment_seq` 段字节 |

同一 `stage_id` 的全部载荷按 `segment_seq` 升序拼接，得到该阶段的逻辑流。重复到达的 `(stage_id, segment_seq)` 只接受首份载荷；后续副本不参与拼接。

## 2. 阶段逻辑流

逻辑流是按行组织的 UTF-8 文本。行尾为 `\n`，可省略最后一行的换行。空行与首字符为 `#` 的注释行忽略。

```text
BEGIN name="阶段1-爬升" time=1700000000000000000
FIELD name="高度" value="1200\n稳定" unit="米"
FIELD name="速度" value="88" unit="m/s"
END time=1700000000800000000
```

- `BEGIN name="..." time=<u64>`：阶段开始标记。`name` 是转义字符串，`time` 为无符号十进制纳秒时间。
- `FIELD name="..." value="..." [unit="..."]`：字段记录。`raw` 是整行原文切片。
- `END time=<u64>`：阶段结束标记。
- 关键字必须位于行首，关键字与参数之间至少一个 ASCII 空格。
- 参数形式为 `key=value` 或 `key="quoted value"`，参数之间以空格分隔。

### 转义

引号字符串支持：

- `\\`、`\"`、`\/`
- `\b`、`\f`、`\n`、`\r`、`\t`
- `\uXXXX`，包括合法 UTF-16 代理对
- `\UXXXXXXXX`，Unicode 标量值

非法转义、孤代理、越界码点或缺位十六进制均产生 `ILLEGAL_ESCAPE`。非法转义的原字节在解码值中按字面保留，不生成替换字符 `U+FFFD`。

## 3. 字节位置

每条阶段记录同时提供两种位置：

- `wire_start`/`wire_end`：原遥测流中的绝对字节区间，左闭右开。它与输入文件偏移一致，不随到达块大小改变。
- `logical_start`/`logical_end`：该阶段按段号拼接后的逻辑字节区间，左闭右开。

标记同时给出 `token` 与 `line` 区段：`token` 只覆盖 `BEGIN` 或 `END` 关键字，`line` 覆盖完整标记行但不含换行。字段给出 `raw_span`、`name_span`、`value_span`、`unit_span`；`raw` 为完整 `FIELD` 行。

缺段位置规则：取缺失段之前最近一个已到段的载荷末尾；若缺失段位于所有已到段之前，则取第一个已到段的载荷开头。未闭合位置取阶段 `BEGIN` token 的线缆起点，并在 detail 中记录检测到的流末尾位置。非法转义位置取反斜杠本身在线缆中的绝对偏移。

## 4. 状态与异常

以下布尔量与状态相互独立，禁止互相替代：

- `has_all_segments`：`1..segment_count` 是否全部到达。
- `has_end_marker`：逻辑流中是否收到有效 `END`。
- `has_illegal_escape`：阶段名或字段中是否存在非法转义。

主状态优先级：

1. 有缺段：`MISSING_SEGMENTS`
2. 无缺段且无结束标记：`UNCLOSED`
3. 有结构性语法错误：`MALFORMED`
4. 有非法转义：`INVALID_ESCAPE`
5. 其它：`COMPLETE`

因此“缺段且末尾也无 `END`”会同时得到 `MISSING_SEGMENTS` 主状态与 `UNCLOSED_STAGE` finding，不会丢失任一类别。`summary.json` 与 `records.jsonl` 同时保留各布尔量。

`findings.jsonl` 的主要类别：

- `MISSING_SEGMENT`：包含 `stage_id`、`segment_seq`、线缆偏移。
- `UNCLOSED_STAGE`：包含阶段标识、开始标记偏移与检测位置。
- `ILLEGAL_ESCAPE`：包含反斜杠的精确线缆偏移。
- `PACKET_CRC_MISMATCH`、`INVALID_SEQUENCE`、`INCONSISTENT_SEGMENT_COUNT`：控制包层面的显式错误。

## 5. 时间范围与交付时刻

- `time_range.start_ns` 取 `BEGIN time`。
- `time_range.end_ns` 取 `END time`；未闭合阶段取已到段的最大 `capture_time_ns`，不补造结束时间。
- `deliverable_at_ns` 为所有唯一已到段 `capture_time_ns` 的最大值。
- `deliverable_at_wire_offset` 为所有唯一已到段线缆载荷末尾的最大值。

完整阶段记录按 `(time_range.start_ns, first_wire_offset, stage_id)` 稳定排序。阶段时间来自包内时刻而非到达顺序，因此跨阶段交错只影响到达顺序，不会扩大或重叠阶段时间范围。

## 6. 查询

`stageflow query --stage-id ID` 只返回该标识对应的阶段：

- 未找到：`{"found":false,"stage_id":ID}`。
- 已收齐且全部内容有效：`complete=true`，`status="COMPLETE"`。
- 未收齐、未闭合或有非法转义：`complete=false`，同时返回已有字段、缺失段和完整的结构标志。

查询不按时间、文件名、最近阶段或相邻键回退。C++ 接口 `Rectifier::query` 可在流尚未结束时调用：已完成全部段的阶段返回完整记录，未收齐阶段返回其当前已到内容与 `found=true, complete=false`。

## 7. 到达形态

包框定器接受任意切分。以下三种送入方式的业务输出必须逐字节一致：

- 每次 1 字节；
- 每次 32 字节；
- 每次 256 KiB。

包、阶段名、UTF-8 字符、字段行或转义序列被切在两次 `feed` 之间时，先按包拼回完整逻辑流，再统一解析。输出文件不依赖到达块大小。
