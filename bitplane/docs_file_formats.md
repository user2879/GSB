# 批次描述与输出文件格式

## 1. 批次描述（文本，逐行键值，`#` 起始为注释）

```
record_count 200000
fields 1 2 3 4 8 12 16 24 1 5
source_order LSB_FIRST        # 或 MSB_FIRST
target_order MSB_FIRST        # 或 LSB_FIRST
plane_count 76
layout 1 4 4 4 4 8 8 8 8 14 14   # 可选、可重复；按记录覆盖布局
```

约束（违反时 `load_descriptor` 抛 `DescriptorError`）：

- `record_count`：1 .. 50,000,000
- `fields`：4 .. 32 个字段，每个位宽 1 .. 24
- `plane_count` 必须等于基础布局字段位宽之和，也必须等于每个
  `layout` 覆盖布局的位宽之和
- 位序关键字仅允许 `LSB_FIRST` / `MSB_FIRST`

## 2. 编码字数组（二进制，按记录连续存放的定长帧）

每条记录一个帧，帧长固定为 `2 + ceil(plane_count/8)` 字节：

| 偏移 | 长度 | 含义 |
| --- | --- | --- |
| 0 | 1 | 编码字宽码：`1`=8、`2`=16、`4`=32、`8`=64 位；其他值拒绝 |
| 1 | 1 | 布局选择器：`0`=基础布局，`k`=第 `k` 个 `layout`（从 1 起） |
| 2.. | `ceil(plane_count/8)` | 打包后的传输位负载 |

负载打包规则（与编码字宽无关，8/16/32/64 仅区别在宽度码）：

- `LSB_FIRST`：传输位 `b` 存放在负载字节 `b/8` 的位 `b%8`
- `MSB_FIRST`：传输位 `b` 存放在负载字节 `b/8` 的位 `7-(b%8)`
- 最后一个字节中超出 `plane_count` 的位为填充位，必须为 0，
  否则该记录以 `BAD_PADDING` 拒绝
- 文件在某记录帧中途结束：该记录及其后记录标记 `TRUNCATED`

## 3. 输出文件

所有二进制输出以 4 字节小端魔数 + 小端 `uint32` 计数开头。

- `*.planes`（魔数 `BPN1`）：`record_count`、`plane_count`，随后是
  位平面主序的打包字节，平面 `p` 占据连续 `ceil(record_count/8)` 字节，
  记录 `r` 在平面 `p` 的位位于字节 `p*stride + r/8` 的位 `r%8`。
  目标位序为 `MSB_FIRST` 时，规范位 `b` 写入平面 `plane_count-1-b`。
- `*.gathered`（魔数 `BGB1`）：聚集后的位字段序列，记录主序，每条记录
  占 `plane_count` 个规范位；字段 `j` 的位偏移等于其前序字段位宽之和。
- `*.status`（魔数 `BST1`）：每记录 1 字节 `RecordStatus`
  （0 OK / 1 TRUNCATED / 2 BAD_WORD_WIDTH / 3 BAD_PADDING /
  4 BAD_LAYOUT_SELECTOR）。
- `*.summary.json`：实际处理记录数、拒绝数、字段总数、位平面数、
  状态计数、字段数直方图、字段位宽直方图、峰值 RSS 与端到端耗时。
