# 输入文件格式

回放文件为 UTF-8 文本，按记录到达顺序逐行排列。空白分隔字段，空行与 `#` 注释行会被忽略。

## 指令行（以 `@` 开头）

- `@standard_period <double>`
  常规观测间隔（单位自定，例如小时）。所有读数都会折算到该标准时段的等效雨量。
  一个文件最多出现一次，且应位于记录之前；缺省为 1.0。
- `@weight <station_id> <double>`
  声明某站点的海拔权重（正数）。未声明的站点权重取 1.0。可在任意时刻出现，
  作用于该站点的全部后续区域加权。

## 记录行（4 个字段）

```
<station_id> <duration> <reading> <missing_flag>
```

- `station_id`：站点标识字符串。
- `duration`：本条观测的时段长度（与标准时段同单位）。不等于标准时段时，
  程序按 `reading * standard_period / duration` 折算，因此不等长时段不会被跳过。
- `reading`：雨量读数。缺测时可为 `NA`/`nan`/`-` 或任意占位数字。
- `missing_flag`：`1`/`true`/`m`/`missing` 表示缺测，`0`/`false` 表示有效。

缺测记录与正常记录一样使序列前进一步，并在输出中占据一行（`status=MISS`），
其估计与区间沿用上一条，绝不形成空洞或被静默丢弃。

## 示例

见 `examples/sample_input.txt`。
