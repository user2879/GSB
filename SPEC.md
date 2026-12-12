# GSB 补绘笔画流 — 线格式与预览内核契约

本文件固定 `gsb` 交付物的输入格式、分片归属规则、路径解码语义、栅格化口径、
状态与原因枚举、输出结构和资源边界。实现只依赖 C++17 标准库与 GoogleTest。

## 1. 文件入口

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 生成本地语料
./build/gsb generate --profile smoke --out-dir data/smoke

# 运行预览内核
./build/gsb run \
  --stream data/smoke/stream.gsbv \
  --reference data/smoke/reference.jsonl \
  --allowlist data/smoke/allowlist.jsonl \
  --out data/smoke/out
```

`run` 的三个输入文件分别为路径帧流、录制端参考掩膜摘要、技术组可呈现清单。
`--out DIR` 生成 `DIR/records.jsonl` 与 `DIR/summary.json`；也可用
`--records-out FILE --summary-out FILE` 显式指定。

任意读取块形状都通过 `--io-chunk BYTES`（别名 `--chunk-size`）控制。分块只影响
`read()` 的调用粒度，不影响帧边界、记录归属或输出。

## 2. 字节帧

所有整数为小端序。帧头固定 40 字节：

| 偏移 | 长度 | 字段 |
|---:|---:|---|
| 0 | 4 | magic，固定 ASCII `GSB1` |
| 4 | 1 | 版本，固定 `1` |
| 5 | 1 | 类型：`1` 元数据，`2` 路径分片 |
| 6 | 1 | 标志位，当前为 0 |
| 7 | 1 | 帧头长度，固定 `40` |
| 8 | 8 | `record_id`，无符号 64 位 |
| 16 | 4 | `payload_size` |
| 20 | 4 | `a`：元数据包为 `total_path_bytes`，分片包为 `chunk_offset` |
| 24 | 4 | `b`：元数据包为 `declared_points`，分片包为 0 |
| 28 | 4 | 保留字段，固定 0 |
| 32 | 4 | 载荷 CRC32 |
| 36 | 4 | 前 36 字节的 CRC32 |

- 元数据包无载荷，声明该记录路径解压后总字节数与声明点数。
- 路径分片包载荷为 `[chunk_offset, chunk_offset + payload_size)` 的路径字节。
- 分片可乱序、可跨记录交错；同一记录的分片必须无冲突地覆盖 `[0,total_path_bytes)`。
- 完全相同且已覆盖的重复分片计数后忽略；重叠字节不一致即 `DUPLICATE_CONFLICT`。
- 帧头或载荷 CRC 不一致的帧不会进入记录几何。
- 流在帧头或载荷中间结束属于 `TRAILING_TRUNCATED_FRAME`；若已读到记录编号，
  该记录必须显式输出为 `INCOMPLETE` 且 `truncated=true`、原因 `TRUNCATED_FRAME`；
  已到部分不得形成掩膜或完整几何。流末其他挂起记录同样输出 `INCOMPLETE`，从而
  与尾帧截断记录使用同一显式到达状态。
- 缺少元数据但已有分片的记录输出 `MISSING_METADATA`。

帧解析器内部只保留当前未完成帧的缓冲；跨任意读取边界继续累积，不重新开始。
若上游把同一逻辑流拆成多个物理段，可写
`--stream segment-1.bin,segment-2.bin,...`；各段按给出顺序视为无接缝单流，
切点可以落在帧头、载荷或 CRC 中间，结论与单文件完全相同。

## 3. 路径差分编码

无符号整数采用 LEB128；有符号整数先做 zig-zag 再写 LEB128。路径是一串操作：

| 操作码 | 名称 | 参数与语义 |
|---:|---|---|
| `0x00` | `END` | 可选结束标记；其后不得再有字节 |
| `0x01` | `MOVE_ABSOLUTE` | `count` 和 `count` 对绝对 `(x,y)` |
| `0x02` | `LINE_ABSOLUTE` | `count` 和 `count` 对绝对 `(x,y)` |
| `0x03` | `MOVE_RELATIVE` | `count` 和 `count` 对增量 `(dx,dy)` |
| `0x04` | `LINE_RELATIVE` | `count` 和 `count` 对增量 `(dx,dy)` |
| `0x05` | `CLOSE` | 无参数 |
| `0x06` | `EMPTY` | 无参数，显式空操作 |
| `0x07` | `REPEAT_PREVIOUS` | `count` 和 `count` 对坐标，沿用上一条绝对/相对线指令 |

规则：

- `count` 为实际随本操作出现的坐标对数，必须与数据一起解码，不按声明点数补点或截点。
- `MOVE` 的第一对点开始新子路径；同一 `MOVE` 的后续坐标对按 SVG 省略重复指令的
  语义视为隐式 `LINE`，计入 `implicit_commands`。
- `REPEAT_PREVIOUS` 是省略指令字母的显式写法；没有可沿用的前一条坐标指令时无效。
- `CLOSE` 从当前点画回本子路径起点；首尾已经重合时不重复落点，也不进行填充。
- 不同子路径之间绝不连线。
- 相对坐标以 64 位有符号累计；累计溢出、截断 varint、负数/非法操作码、
  激活子路径前出现线操作都属于 `INVALID_PATH`。
- 点数统计为所有成功读取的坐标对。`actual_points != declared_points` 时输出
  `DECLARED_POINT_MISMATCH`，有效几何仍按实际点保留用于审计，但不得判为完整成功。
- 子路径只有一个点时输出 `SINGLE_POINT_SUBPATH`（即使随后闭合）。
- 显式 `EMPTY`、零坐标对操作或整个记录没有坐标点均输出 `EMPTY_OPERATION`。
- 有效但包含省略写法的记录状态仍为 `COMPLETE`，同时带 `IMPLICIT_COMMAND` 标志。

## 4. 栅格化

- 默认固定分辨率为 `512 × 512`；可用 `--canvas WIDTHxHEIGHT` 改动。未显式指定
  `--canvas` 时，若参考摘要带统一 `width`/`height`，内核采用该分辨率；摘要内部尺寸
  不一致则拒绝运行。
- 输入整数坐标直接映射到像素单元；不整体平移、不做半像素偏移。整数格网边界坐标
  仍落在其自身像素。
- 段内端点使用整数 Bresenham。端点越界时先裁剪到画布闭区间，再按同一 Bresenham
  规则落格；超大正负增量不会按步数分配内存。
- `valid_pixels` 为去重后的有效像素数；`bbox` 为 `[min_x,min_y,max_x,max_y]`，
  空掩膜为 `null`。
- 掩膜摘要为宽度、高度及行优先 64 位位图字的 FNV-1a 64 位结果，输出为 16 位十六进制。

## 5. 参考摘要与可呈现清单

`reference.jsonl` 每行一个对象：

```json
{"record_id":17,"width":512,"height":512,"valid_pixels":1834,
 "bbox":[20,31,244,190],"mask_digest":"8e51c7f03a93d1b2",
 "status":"COMPLETE","flags":["IMPLICIT_COMMAND"]}
```

- `valid_pixels` 必填；也接受 `pixel_count`。
- `bbox` 可为四元数组或 `null`；也接受 `bounding_box`。
- `status` 用于核对状态结论；接受本文件中的状态名。
- `mask_digest`/`digest` 可选，接受十进制、`0x` 十六进制或十进制字符串。
- 同一 `record_id` 的重复摘要必须完全一致，否则拒绝整次运行。

`allowlist.jsonl` 每行可为 `{"record_id":17,"presentable":true}`，也可只写记录编号。
清单为独立的可呈现正面清单；可解码且完整的清单记录输出 `PRESENTABLE`。若清单记录
同时存在截断、缺分片或非法路径，仍必须按第 2、3 节输出退回状态并计入
`allowlist_disagreements`，不得用清单覆盖结构性缺失。

## 6. 记录结论

状态 `state`：

`COMPLETE`、`INCOMPLETE`、`MISSING_METADATA`、`EMPTY_OPERATION`、
`SINGLE_POINT_SUBPATH`、`DECLARED_POINT_MISMATCH`、`INVALID_PATH`、
`DUPLICATE_CONFLICT`。

结论 `conclusion`：

- `PRESENTABLE`：完整几何且参考有效像素差绝对值不超过 3、包围盒四边差绝对值均不超过 1；
  或属于技术组正面清单中的可解码完整记录。
- `NEEDS_REVIEW`：完整几何但像素数或包围盒超限。每条均同时输出 `pixel_delta`
  与 `bbox_delta.left/top/right/bottom/max`，正值表示相对参考向右/向下/向外偏移。
- `RETURN_TO_STATION`：截断、缺分片、缺元数据、冲突、非法路径、单点子路径、
  空操作或声明点数不符。

原因类别为稳定字符串，例如 `MATCH`、`PIXEL_COUNT_MISMATCH`、`BBOX_MISMATCH`、
`PIXEL_AND_BBOX_MISMATCH`、`MISSING_FRAGMENTS`、`TRUNCATED_FRAME`、
`DECLARED_POINT_MISMATCH`、`SINGLE_POINT_SUBPATH`、`EMPTY_OPERATION`、
`INVALID_PATH`、`MISSING_METADATA`、`DUPLICATE_CONFLICT`。`reason_categories`
保留全部路径标志，主 `reason` 为第一条。

`records.jsonl` 严格按 `record_id` 数值升序输出。每条至少包含：

```json
{"record_id":17,"state":"COMPLETE","conclusion":"PRESENTABLE","reason":"MATCH",
 "complete":true,"mask":{"width":512,"height":512,"valid_pixels":1834,
 "bbox":[20,31,244,190],"digest":"8e51c7f03a93d1b2"},
 "pixel_delta":0,"bbox_delta":{"left":0,"top":0,"right":0,"bottom":0,"max":0}}
```

未收齐记录的 `mask` 为 `null`，`missing_bytes` 为正，`complete=false`；
尾帧截断造成的未收齐记录另有 `truncated=true` 与 `reason=TRUNCATED_FRAME`。
不会输出半截几何。参考摘要中的旧别名 `TRUNCATED` 按 `INCOMPLETE` 接受。

`summary.json` 给出记录数、三类结论数、清单差异数、状态差异数、复现匹配率、
输入字节、帧数、截断帧数、耗时与进程峰值 RSS。`reproduction_match_ratio` 的
分母只包含“有参考摘要、完整且几何可靠”的记录。

## 7. 资源与确定性

- 输入流按固定 I/O 缓冲顺序读取；帧内载荷只复制一次，完整记录按 `record_id`
  聚合。未完整记录只保留已覆盖字节和覆盖位图。
- 参考摘要与清单在记录开始解码前加载；输出摘要不保留完整掩膜，只保留每记录摘要。
- 默认 512×512 掩膜每记录约 32 KiB 位图；生成一批 2400 条记录时位图逐条释放。
- 中间文件与结果文件通过原子改名写入；正常批次输出远低于 64 MiB。
- 同一输入在逐字节、32 B、256 KiB 等任意块形状下的记录编号、掩膜摘要、状态和原因类别
  逐条一致。时间与 RSS 字段可随运行波动，不参与逐记录一致性比较。

## 8. 错误码

| 退出码 | 含义 |
|---:|---|
| 0 | 成功 |
| 2 | 命令行参数错误 |
| 3 | 输入格式、参考摘要、清单或数据错误 |
| 4 | 文件创建、读写或替换失败 |
