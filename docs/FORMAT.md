# CAL64 定长批记录线格式与归档口径

本工程面向“采样站上送的整批检定记录”这一业务场景。题面只约束“定长 64 B、首尾相接、
无分隔、跨文件延续、两站交错”，未给出字段布局；因此本仓库用一套带 `CAL6` 魔数的
小端二进制契约 `CAL64-RECORD-V1` 锁定实现，并由 `tools/generate_corpus.py` 生成
符合该契约的本地语料、由 `tools/acceptance.py` 独立对账。真实环境若已有不同线格式，
只需在 `include/calbatch/format.hpp` 的解码层替换字段映射，成帧/聚合/对账层无需改动。

## 1. 记录布局（恰好 64 字节，小端）

| 字节偏移 | 长度 | 字段 | 类型 | 说明 |
|---:|---:|---|---|---|
| 0 | 4 | `magic` | bytes | 固定 ASCII `CAL6`（`43 41 4C 36`） |
| 4 | 4 | `station_id` | u32 LE | 采样站号 |
| 8 | 4 | `batch_id` | u32 LE | 批次号 |
| 12 | 4 | `sequence` | u32 LE | 记录序号（仅溯源，不参与去重） |
| 16 | 2 | `flags` | u16 LE | 预留标志位 |
| 18 | 2 | `sample_count` | u16 LE | 有效测量通道数，契约固定为 5；`0` 或 `>5` 判为结构异常 |
| 20 | 4 | `quality` | u32 LE | 质量标志/保留字 |
| 24 | 40 | `measurements[5]` | 5 × IEEE-754 binary64 LE | 五个测量值 |

Python 打包表达式：

```python
struct.pack('<4sIIIHHI5d', b'CAL6', station_id, batch_id, sequence,
            flags, sample_count, quality, v0, v1, v2, v3, v4)
# struct.Struct('<4sIIIHHI5d').size == 64
```

C++ 编解码见 `include/calbatch/format.hpp` 的 `encodeRecord` / `decodeRecord`，
不依赖主机字节序（大端主机上会做 `bswap`）。

## 2. 成帧与任意切块一致性

- 一个批文件是若干个首尾相接的 64 B 记录块，文件长度不必是 64 的整数倍。
- `calbatch::RecordFramer` 维护至多 63 B 的跨块前缀：
  - 每次 `feed(data, len, base_offset, emit)` 先拼上一次残留；
  - 拼满 64 B 立即回调一条完整记录，回调偏移是该记录在**文件内的绝对偏移**；
  - 剩余不足 64 B 的部分作为新的 `carry`，记录其起点偏移。
- 读取粒度 `--chunk-size` 可取 1 B 到数 MiB；验收矩阵覆盖
  `4096 / 4097 / 65537 / 1048576 / 8388608`，C++ 单测进一步对 1..160 固定块长
  与 300 组随机切分（含块边界落在站号/批次号字段中间）做逐字节偏移断言。
- 因此切分位置不会造成漏判、重判或站批归属错位；不同切块下四张语义表逐字节一致。

## 3. 三类显式分类（均不进入采信条数）

分类结果写入 `classifications.tsv` 与 `classifications.jsonl`，每条带类别、
`admissible=false`、文件索引/文件名、`[start_offset, end_offset)`、
记录区与测量区偏移、可解码出的站号/批次号与明细。

| 类别 | 触发条件 | 偏移口径 | 站批归属 |
|---|---|---|---|
| `ZERO_MEASUREMENT_SECTOR` | 完整 64 B 块的测量区 `[24,64)` 共 40 字节全为 0 | 记录区 `[r,r+64)`；测量区 `[r+24,r+64)` | 用头部 `station_id/batch_id` 计入该批 `zero_sectors` |
| `TRUNCATED_TAIL_RECORD` | 文件 EOF 后成帧器残留 `1..63` 字节 | `[tail_start, tail_start+len)` | 长度 ≥8 解站号、≥12 解批次号；可解则计入该批 `tail_fragments`，否则 `has_station/has_batch=false` |
| `MALFORMED_RECORD` | 完整块但 magic 非 `CAL6`，或 `sample_count` 为 0 / >5 | `[r,r+64)` | 仍按头部键计入该批 `malformed_records`，隔离不采信 |

关键口径：

- 三类内容的计数都**不**进入 `accepted_records`（站点检定条数）。
- 全零测量扇区一律 `admissible=false`，即使头部站批齐全也不得写成正常检定值。
- 每个文件最多产生一个尾部残片（定长流中半截记录只可能出现在 EOF）。
- 分类条目数量 = 注入/实际检出的异常事件数，验收用独立 `truth.json` 做多重集合比对，
  分类结论缺失数为 0。

## 4. 登记清单 `ledger.tsv`

支持 TSV（默认）、CSV、分号、竖线或空白分隔；自动识别 BOM、`#` 注释；
表头支持规范英文列名与常见中文别名（`站号/批次号/登记条数/超限条数/下限/上限` 等），
也支持无表头按 `station_id,batch_id,expected_records,expected_over_limit,lower_limit,upper_limit`
顺序解析。规范表头：

```text
station_id	batch_id	expected_records	expected_over_limit	lower_limit	upper_limit
```

- `expected_records`：该站批**应采信**的完整检定记录条数（不含全零扇区/尾部/坏块）。
- `expected_over_limit`：登记的越限记录条数；一条记录只要任一有效测量值
  （前 `sample_count` 个通道，本契约为 5）落在 `[lower_limit, upper_limit]` 之外，
  该记录计 1 条超限。非有限值不参与越限判定。
- 清单中 `(station_id,batch_id)` 必须唯一，否则直接报错。

## 5. 聚合与对账恒等式

- 扫描按文件排序后单遍进行；聚合键为 `(station_id,batch_id)` 的 `std::map`，
  同一批次在多个文件/多个读取块中出现只产生一条 `BatchReport`
  （`batch_conclusions = 唯一键数`，`duplicate_batch_conclusions` 恒为 0）。
- `source_files` / `file_mask` 记录该键的完整块与可归属尾部出现在哪些文件，
  `source_file_count >= 2` 即 `cross_file=true`。
- 站点 `observed_records` 直接由该站各批次 `accepted_records` 求和得到；
  `identity_difference = |Σ station.observed_records − result.accepted_records|` 恒为 0。
- 处置码优先级与含义见 `src/archive.cpp` 的 `classifyBatch` 与站点汇总：

| 状态/动作码 | 触发 | 建议处置 |
|---|---|---|
| `MATCH` / `MATCH_WITH_EXCLUDED_STRUCTURED_CONTENT` / `ARCHIVE_OK` | 条数与超限均一致（后者表示另有被隔离结构内容） | 正常出账 |
| `TAIL_TRUNCATION_COUNT_MISMATCH` / `REPAIR_FILE_TAIL_ONLY` | 缺额 `expected−accepted > 0` 且恰好等于该批可归属尾部碎片数 | 只修补/重传文件尾部残片，不补整批 |
| `MISSING_BATCH` / `REQUEST_FULL_BATCH_RETRANSMISSION` | 登记批零可采信记录且尾部不能解释整批缺额 | 要求站端补传整批 |
| `RECORD_COUNT_SHORTAGE` / `EXTRA_RECORDS` / `REQUEST_FULL_BATCH_RETRANSMISSION` | 条数不符且不能由尾部完全解释 | 补传整批并核对切分文件 |
| `OVERLIMIT_COUNT_MISMATCH` / `RECHECK_LIMITS_AND_RESEND_BATCH` | 条数一致但超限计数不符 | 回传原始记录、按同一限值口径复核，必要时整批重传 |
| `UNREGISTERED_BATCH` / `REQUEST_REGISTRATION_OR_FULL_UPLOAD` | 实收站批不在清单 | 核对登记或整批上传 |

站点级动作：存在整批类差异 → `REQUEST_FULL_BATCH_RETRANSMISSION`；
否则差异仅为尾部可修补 → `REPAIR_FILE_TAIL_ONLY`；
否则（仅超限口径等）→ `RECONCILE_REGISTRATION`；无差异 → `ALL_MATCH`。
逐站逐批明细始终在 `differences.tsv` / `archive_report.txt` 中给出。

## 6. 输出产物

输出目录（`--out`）包含：

| 文件 | 内容 |
|---|---|
| `summary.json` | 总量计数、恒等式、吻合数、耗时、`ru_maxrss` 峰值 RSS（KiB）、两组性能组合判定 |
| `archive_report.txt` | 中文归档结论：总量、合并、分类边界、逐批差异与处置、资源组合 |
| `station_summary.tsv` | 每站登记/实收条数、批次数、零扇区/尾部数、匹配位、站点动作与建议 |
| `batch_summary.tsv` | 每站批一条：状态、动作、来源文件、各类计数、超限与登记差值 |
| `differences.tsv` | 全部异常站批的逐字段差异、证据（来源文件/计数）、动作与建议 |
| `classifications.tsv` | 全部尾部/全零/坏块分类（TSV） |
| `classifications.jsonl` | 同上（JSON Lines，含完整偏移字段） |

`summary.json` 中的 `timing_seconds` 是引擎内部“解析开始到三张明细表写就”的耗时；
验收脚本另外以子进程墙钟（含进程启动与全部文件写盘）作为性能组合的判定依据，
并以二进制自报的 `getrusage(RUSAGE_SELF).ru_maxrss` 作为峰值 RSS。
