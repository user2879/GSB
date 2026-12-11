# 样本投递轮转流 — 线格式与还原内核契约

本文件定义 `delivery-kernel` 读取的样本投递流。轮转文件的文件名只负责顺序；
解析器把它们视为**无接缝的单一字节流**。文件切点可以落在任意字节上：行、
转义序列、UTF-8 多字节字符、代理对、嵌套块或结束标记的中间均允许。

## 1. 记录

一次投递是一条连续记录：

```text
@BEGIN|<delivery-id>
<body>
@END|<end-status>
```

启动行与结束行各占一行。`<body>` 包含以下行：

```text
<key> = <value>
<block-name> { <item>; <item>; ... }
<block-name> {}
<block-name> {
  ...
}
@STATUS|<source>|<state>|<message>
# comment
<blank>
```

- 参数名、参数值、块名、投递标识、来源、状态、消息和结束状态都使用
  §2 的反斜杠词法。
- 块可以任意嵌套；空块与只含一个子项的块均为合法记录。
- 一行块体中的多个标量项以未转义的 `;` 分隔。
- 参数值内的 `{`、`}`、`|`、`=`、`;` 不需要特殊处理，只有参数名/块名
  位置的分隔符需要转义。值内裸 LF 不允许，换行以 `\n` 表示。
- 记录之间允许空行和 `#` 注释。注释不进入参数字面量。
- 为兼容运维旧脚本，`BEGIN`/`END`/`STATUS` 与 `DELIVERY-BEGIN`/
  `DELIVERY-END` 也是可接受的标记拼写；规范写法仍是 `@BEGIN`/`@END`/
  `@STATUS`。

一条投递在收到完整 `@END` 行时才原子提交。此前只进入当前记录缓冲；因此
文件切换、读取节奏和喂入块大小不会改变结果。

## 2. 转义与 UTF-8

| 写法 | 结果 |
|---|---|
| `\\` | 反斜杠 |
| `\"` `\'` | 引号 |
| `\n` `\r` `\t` `\b` `\f` `\a` `\v` | 对应控制字符 |
| `\xHH` | 一个字节（最终必须组成合法 UTF-8） |
| `\uXXXX` | Unicode 码位 |
| `\uD800-\uDBFF\uDC00-\uDFFF` | 成一个码位的代理对 |
| `\UXXXXXXXX` | 8 位十六进制码位 |
| `\ooo` | 1–3 位八进制字节 |
| `\p`（p 为非字母数字标点或空白） | 原样引用 p，例如 `\ `、`\=`、`\|` |

解码结果必须是合法 UTF-8。解码器拒绝过长编码、孤立代理、截断序列和
大于 `U+10FFFF` 的码位；不会把坏字节替换成 `U+FFFD`。合法多字节中文与
转义写法解码后必须逐字节一致。

## 3. 位置

每个位置同时给出：

- `*_file`：轮转文件名（不含目录）；
- `*_offset`：该文件内从 0 开始的字节偏移；
- `*_logical`：全部轮转文件按序拼接后的从 0 开始偏移。

记录字段含义：

- `start_*`：`@BEGIN` 行的第一个字节；
- `end_*`：`@END` 行的第一个字节；
- `end_complete_*`：`@END` 行最后一个字节之后的位置。若该位置恰好是文件
  切点，记为前一文件的 `size`，不是后一文件的 0。

这些规则使同一原始语料在不同切分方案下的 `*_logical` 完全一致，而实际
文件位置可由切分清单逐条换算核对。

## 4. 错误与恢复

已提交记录不会因后续错误而撤回。错误记录整块不提交，并在下一个
`@BEGIN` 或流尾重新同步。首个错误决定记录的错误类别。

| 类别 | 含义 |
|---|---|
| `BAD_BEGIN` | 启动行缺标识或结构错误 |
| `BAD_END` | 结束行缺状态或结构错误 |
| `BAD_ESCAPE` | 非法/不完整反斜杠转义 |
| `LONE_SURROGATE` | 孤立或不成对代理 |
| `BAD_UTF8` | 解码值不是合法 UTF-8 |
| `BAD_PARAM` | 参数名/块名结构错误 |
| `BAD_STRUCTURE` | 括号不平衡或单行块体非法 |
| `BAD_STATUS` | 状态消息缺来源或结构错误 |
| `MISSING_END` | 新投递开始前旧投递没有结束行 |
| `STRAY_DATA` / `STRAY_STATUS` / `STRAY_END` | 记录外杂散内容 |
| `LINE_TOO_LONG` | 单行超过内核上限 |
| `UNCLOSED_DELIVERY` | 流结束时仍未闭合 |

错误位置尽量指向触发错误的字节；`BAD_END` 指向结束行首，
`UNCLOSED_DELIVERY` 指向记录起点。挂起清单另外给出记录**当前停在**的
文件内偏移和逻辑偏移。

## 5. 输出

### `deliveries.jsonl`

每条已提交投递一行，字段固定：

```json
{
  "delivery_id": "...",
  "end_status": "...",
  "start_file": "...", "start_offset": 0, "start_logical": 0,
  "end_file": "...", "end_offset": 0, "end_logical": 0,
  "end_complete_file": "...", "end_complete_offset": 0,
  "end_complete_logical": 0,
  "record_bytes": 0,
  "params": {},
  "param_entries": [],
  "statuses": [],
  "raw_record": "..."
}
```

- `params`：按嵌套块还原的对象；同一层重复键保留到达顺序，JSON 消费者
  通常取最后值，完整序列见 `param_entries`。
- `param_entries`：每个标量项的完整路径、解码后的键/值、写入时的键/值
  字面量、原行文本及逻辑行偏移。
- `statuses`：按到达顺序保存 `source`、`state`、`message` 和原行。
- `raw_record`：从 `@BEGIN` 首字节到 `@END` 行尾（含换行，若存在）的
  精确原文。JSON 只对引号、反斜杠和控制字符做最小转义，中文原样输出。

### `errors.jsonl`

每行至少包含 `category`、`file`、`offset`、`logical_offset`。记录内的
错误还带 `delivery_id` 与 `record_start_*`。

### `pending.jsonl`

原子更新的实时快照，每个尚未结束的投递一行，包含 `delivery_id`、
`start_*`、`current_file`、`current_offset`、`current_logical`、
`buffered_bytes`、`healthy` 和当前块路径。每处理一个轮转文件及按
`--status-every` 字节间隔更新，读者不会看到半截文件。

### `pending-history.jsonl`

按快照滚动记录挂起集合，供值班屏与验收脚本观察处理过程中“当前停在哪个
文件、哪个偏移”。

### `summary.json`

字节数、文件数、交付数、错误数、未闭合数、原文总量、最大行宽、耗时和
进程峰值 RSS（KiB）。

## 6. 资源模型

- 文件按排序后的顺序逐个 `open`/`read`，不一次性 mmap 全部轮转文件。
- I/O 缓冲固定为 1 MiB。
- 当前记录原文、参数 JSON、条目光片、状态光片各有 4 MiB 内存阈值；超过
  后自动溢出到匿名临时文件，提交时流式写出并立即释放。
- 已提交记录不驻留内存；错误元数据即时写出；挂起状态只保留一条当前记录。
- 因此峰值 RSS 与语料总量、单个超大块大小及轮转文件个数均不线性相关。

验收脚本在 168,031,053 字节语料、24 MiB 单文件和 5,255,225 字节嵌套块上
测得逐字节/1 MiB 突发均低于 45 MiB RSS 与 9 s（本机参考值）。
