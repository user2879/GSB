# RailReveal/1 跨块运行揭示整流协议与验收说明

## 1. 交付背景与数据边界

本题工作区基线仓库最初只有题面 `README.md`，没有挂载题面所述的真实铁路语料、调度中心核对清单或状态位置清单。已检查工作区、`/home/zsl/feedback`、WSL 反馈数据目录、任务 JSON 和 `/tmp` 任务记录，均未发现本题专用数据文件；旧的 `artifacts/scripts/uidfc5909d3-default-81/B-run.cmd` 属于另一个量子恢复任务，与本题无关。

因此本交付采用与参考同类“任意切分流式 Parser + 更正/撤销净结算”任务一致的可验证范式：

1. 实现通用 C++17 字节块整流内核；
2. 定义确定性的 `RailReveal/1` 行式 UTF-8 协议，覆盖题面全部业务边界；
3. 用 Python 标准库生成 9 MiB/600 条和 32 MiB/2000 条语料；
4. 生成器内的独立 Python 账本按到达顺序模拟结算，产出期望清单；
5. `tools/acceptance.py` 对四种规定到达形态逐行零差异比较，并校验跨形态哈希、替换字符和性能阈值；
6. GoogleTest 覆盖编解码、任意切分、偏移、边界、更正/撤销/重复登记和损坏隔离。

如果评测环境之后注入真实调度中心语料，而其字段名或报文封装与 `RailReveal/1` 不同，应在 `src/stream_parser.cpp` 前增加格式适配器；字节增量状态机、偏移映射、Rectifier 净结算和验收器可继续复用。

## 2. 构建与一键验收

```bash
# 构建 Release
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"

# 单元测试
ctest --test-dir build --output-on-failure

# 生成 functional/min/max 语料与独立期望清单
python3 tools/generate_corpus.py

# 运行四形态 + functional 额外随机切分验收
python3 tools/acceptance.py

# 或一条命令完成构建、测试、生成和验收
bash tools/run_acceptance.sh
```

直接运行内核：

```bash
./build/rail_rectify work/corpus/max/stream.reveal work/runs/max-burst burst:256k
./build/rail_rectify stream.reveal out byte
./build/rail_rectify stream.reveal out bytes:16
./build/rail_rectify stream.reveal out chunk:4096
./build/rail_rectify stream.reveal out burst:256k
```

支持的到达形态：

- `byte`：每次向内核 `feed(data, 1)` 一个字节；
- `bytes:16`：每次恰好 16 字节；
- `chunk:4096`：每次 4096 字节；
- `burst:256k`：每次 262144 字节；
- 通用形式 `bytes:N` 与 `chunk:<KiB>` 也可用于额外切分测试。

CLI 内部使用 1 MiB 读缓冲，但送给内核的块大小严格由模式决定；`byte` 模式没有整文件读取后一次性解析。

## 3. RailReveal/1 语法

流是首尾相连的 UTF-8 文本行，行尾为 `\n`，兼容行尾 `\r\n`。所有偏移均为从整个流第一个字节开始的绝对字节偏移，不是 Unicode 字符下标。

### 3.1 命令边界

```text
@RR1|ID=RV-100|KIND=REVEAL|CATEGORY=SPEED_LIMIT|SPEED=120
...
@END|ID=RV-100
```

- `@RR1` 开始一条命令；`@END` 结束一条命令。
- `ID` 是命令编号；缺失时内核生成 `UNKNOWN-<seq>`，但确定性语料均提供 ID。
- `KIND=REVEAL|CORRECTION|CANCELLATION`，大小写会规范化为大写。
- `CATEGORY` 可由头部给出；未给出时按内容推导为 `SPEED_LIMIT`、`BLOCKADE`、`SPEED_BLOCK` 或 `HEADER_ONLY`。
- 头部 `SPEED` 是整数 km/h；纯封锁或仅头部命令可为空或不出现。
- 若新的 `@RR1` 到达时上一条命令仍无 `@END`，上一条被标记为 `UNCLOSED_COMMAND`，位置为其上一条 `@RR1` 行首；新命令正常开始。
- EOF 时仍未结束的当前命令产出 `UNCLOSED_COMMAND`，`end_offset` 等于流总字节数。

### 3.2 区段与封锁区间

```text
SECTION|ID=S1|LINE=京沪线|FROM=北京西|TO=廊坊|START=K102+300|END=K105+800|SPEED=120
BLOCK|ID=B1|LINE=京沪线|FROM=廊坊|TO=天津|START=K106+000|END=K108+500|REASON=施工
```

里程支持：

- `K102+300`：102 km + 300 m，输出 `102300` 米；
- `K102300`：102300 km 的简写；
- 纯整数 `102300`：直接按米解释；
- 末尾 `m/M` 会被去除。

区段速度缺省时继承命令头部速度；显式 `SPEED` 必须是 `0..1000` 的整数前缀。`END < START`、缺少里程、缺少线路/站名、里程不可解析或字段含非法转义都会使该结构行无效，并给所属命令增加 `INVALID_SECTION_LIST` 或 `ILLEGAL_ESCAPE` 发现项。无效区段不会进入 `sections`，但同一命令中此前已合法解析的其他结构不受影响。

### 3.3 转义与中文规范化

字段值中的管道符使用反斜杠转义，因此 `\|` 不会被当作字段分隔符。支持：

- `\\`：反斜杠；
- `\"`、`\'`：引号；
- `\|`：管道符；
- `\n`、`\r`、`\t`、`\0`；
- `\uXXXX` 与 UTF-16 代理对；
- `\Uxxxxxxxx`。

非法转义的 `Finding.offset` 指向 raw 值中的反斜杠绝对字节位置。由于多字节中文占 3 字节，生成器和验收器均按 UTF-8 字节长度而不是 Python 字符下标计算位置。

解码后执行规范化：

- 去除首尾 ASCII/Unicode 空白；
- 折叠连续空白；
- 全角 ASCII `U+FF01..U+FF5E` 转半角；
- 全角空格 `U+3000` 转普通空格。

输出 JSON 和中文文本报告均写真实 UTF-8 中文；验收扫描 `U+FFFD` 的 UTF-8 字节序列 `EF BF BD`。

### 3.4 更正与撤销事件

更正/撤销可以是独立包装命令：

```text
@RR1|ID=EV-COR-1|KIND=CORRECTION|CATEGORY=CORRECTION
EVENT|SEQ=1|OP=CORRECT|TARGET=RV-100|SECTION=S1|FIELD=SPEED_KMH|VALUE=80
@END|ID=EV-COR-1

@RR1|ID=EV-CAN-1|KIND=CANCELLATION|CATEGORY=CANCELLATION
EVENT|SEQ=1|OP=REVOKE|TARGET=RV-100
@END|ID=EV-CAN-1
```

`CORRECT` 支持字段：

- `SPEED_KMH` / `SPEED`：改写命令总限速，并同步到所有区段速度；
- `CATEGORY`；
- `NOTE` / `REMARK`；
- `START_M` / `START`、`END_M` / `END`；
- `LINE`、`FROM_STATION` / `FROM`、`TO_STATION` / `TO`。

带 `SECTION=<id>` 时只选择匹配的 `SECTION.id` 或 `BLOCK.id`；不带时作用于全部区段和封锁区间。目标元素不存在、里程/速度非法或字段未知时，事件标记 `applied=false`，包装命令处置为 `CORRECTION_TARGET_MISSING` 或 `REVOCATION_TARGET_MISSING`，并进入 `manual-review.txt`。

## 4. 整流与净结算规则

`Rectifier` 严格按解析回调的到达顺序维护 `ledger_`：

1. 每条 `@RR1` 命令都形成一行全量账本，包括普通揭示、更正包装、撤销包装、重复登记、损坏命令和未闭合命令。
2. 只有 `status=OK` 且 `kind=REVEAL` 的命令可成为生效揭示。
3. 同一 `command_id` 出现第二份有效 REVEAL 时，只保留 `latest_reveal_` 指向的最新承认版本；旧行：
   - 普通重复：`SUPERSEDED_BY_DUPLICATE`、`effective=false`；
   - 旧版曾被撤销后又重复登记：旧撤销行变为 `SUPERSEDED_AFTER_REVOCATION`。
4. `REVOKE` 将目标 REVEAL 置为 `effective=false`、`disposition=REVOKED`，并增加 revision。
5. 撤销后同一 ID 再次完整登记时，新 REVEAL 进入生效清单；旧 REVOKED 行按重复登记规则标记为 `SUPERSEDED_AFTER_REVOCATION`。
6. `CORRECT` 顺序改写目标当前字段；一条包装命令可含最多 6 个事件，上限语料已覆盖 6 次连续更正。
7. 含 `ILLEGAL_ESCAPE`、`INVALID_SECTION_LIST` 或 `UNCLOSED_COMMAND` 的命令不参与结算事件，也不修改已有命令状态；其前一条完整命令仍在 `dispatch.jsonl`。
8. 仅含更正/撤销事件的包装命令不进入限速/封锁 `dispatch.jsonl`，但始终在 `ledger.jsonl` 中保留，并给出 `CORRECTION_APPLIED`、`CORRECTION_TARGET_MISSING`、`REVOCATION_APPLIED` 或 `REVOCATION_TARGET_MISSING`。
9. 仅头部、无区段/封锁的 REVEAL 保留为 `HEADER_ONLY_EFFECTIVE`，不会因缺少区段消失。
10. `COMMAND_ID_MISMATCH` 和未知行只作为账本内诊断，不进入 `findings.jsonl` 的三类业务状态清单。

## 5. 输出文件

每次运行输出到指定目录：

- `ledger.jsonl`：到达顺序的逐命令全量账本；字段包括 `seq`、`command_id`、`kind`、`category`、`status`、`disposition`、`effective`、`needs_manual_review`、偏移、`speed_kmh`、`note`、`revision`、`final_source_seq`、`sections`、`block_intervals`、`events`、`findings`。
- `dispatch.jsonl`：当前有效且结构完好的 REVEAL，即当班可下达清单；顺序为到达顺序中最终仍生效的命令。
- `findings.jsonl`：三类业务异常的扁平清单，字段为 `seq`、`command_id`、`category`、`message`、`offset`、`line_start`。
- `latencies.jsonl`：每条账本命令的结算耗时样本。
- `summary.json`：命令数、生效数、人工核对数、状态/类别/处置计数和性能指标。
- `dispatch.txt`：中文司机可执行限速与封锁清单。
- `manual-review.txt`：必须线下向调度中心核实的命令及字节位置。

验收器比较 JSON 业务结构时忽略措辞型 `message`，但精确比较类别、偏移、顺序、状态、处置、生效标志和全部业务字段；四种到达形态的三个 JSONL 文件还做 SHA-256 一致性校验。

## 6. 确定性语料

`tools/generate_corpus.py --out work/corpus` 生成：

| Profile | 字节数 | `@RR1` 命令数 | dispatch 行数 | findings 行数 | 用途 |
| --- | ---: | ---: | ---: | ---: | --- |
| `functional` | 3,706 | 19 | 8 | 5 | 定向边界与额外随机切分 |
| `min` | 9,437,184（9.000 MiB） | 600 | 589 | 5 | 下限规模 |
| `max` | 33,554,432（32.000 MiB） | 2000 | 1989 | 5 | 上限规模与 6 事件更正 |

每个 profile 同时写出：

- `stream.reveal`；
- `ledger.expected.jsonl`；
- `dispatch.expected.jsonl`；
- `findings.expected.jsonl`；
- `manifest.json`（seed、精确字节/命令数、场景计数、阈值）；
- `rules.json`（整数限速、米整数里程、规范化和转义口径）。

functional/min/max 共用同一组 19 条定向探针，包括：

- 中文明文、`\uXXXX`、代理对和 `\Uxxxxxxxx`；
- `\\`、`\|` 转义及跨块切分；
- 一条目标命令连续 6 个更正事件，分别改速度、起点站名、终点站名、起止里程和备注；
- 更正 → 撤销 → 同 ID 重新登记；
- 同一 ID 两份完整登记，后到者生效；
- 仅更正包装且目标缺失；
- 仅撤销包装且目标缺失；
- 仅头部无区段命令；
- 非法转义及精确反斜杠偏移，并包含其导致的次生区段结构错误；
- 非法里程区段；
- 终点里程小于起点；
- 损坏命令前的完整有效命令；
- 末尾无 `@END` 未闭合命令。

规模语料中其余命令为确定性批量 REVEAL，按索引轮换线路、站名、里程、限速、区段/封锁组合和中文+ASCII 备注填充。填充字节按每条命令固定结构精确分配，因此 min/max 文件分别恰好为 9 MiB 和 32 MiB，总命令数恰好为 600/2000；增加填充没有通过删减命令凑规模。19 条定向探针位于批量命令之前，但 `F-UNCLOSED` 被特意移动为 min/max 流的最后一条命令，因此规模验收直接覆盖 EOF 尾未闭合，而不仅是新命令抢占旧未闭合命令。

除规定四形态外，验收还在 functional 上运行 `bytes:3`、`bytes:13`、`bytes:97` 和 `chunk:1`，并要求与期望清单零差异。

## 7. 指标口径与本机实测

CLI 计时窗口从开始读流前启动，到 `parser.finish()` 和 Rectifier 结算完成结束；包含缓冲读入、字节块解析和净结算，不包含进程启动、结果文件序列化和验收器比较。吞吐：

```text
throughput_mib_per_s = bytes / 1048576 / rectify_seconds
```

峰值常驻内存读取 Linux `/proc/self/status` 的 `VmHWM`。时延样本是每条命令从 `Rectifier::submit` 进入到账本/事件结算完成的 `steady_clock` 纳秒差；`summary.json` 使用最近秩计算 P50/P95/P99/Max。

最后一次完整执行 `bash tools/run_acceptance.sh` 时，共享 WSL 机器（16 逻辑 CPU，同时有其他反馈任务的浏览器/全盘搜索负载）的报告值如下；该报告由 `work/acceptance/report.json` 生成：

| Profile | 模式 | 吞吐 MiB/s | VmHWM KiB | P99 ns |
| --- | --- | ---: | ---: | ---: |
| min | byte | 36.659 | 14,616 | 41,204 |
| min | bytes:16 | 41.096 | 14,616 | 50,023 |
| min | chunk:4096 | 70.260 | 14,628 | 38,450 |
| min | burst:256k | 62.968 | 15,164 | 15,433 |
| max | byte | 36.250 | 38,896 | 43,768 |
| max | bytes:16 | 46.587 | 38,896 | 18,735 |
| max | chunk:4096 | 57.785 | 38,908 | 57,893 |
| max | burst:256k | 42.526 | 39,452 | 74,193 |

这轮运行中，另一个并行任务正在执行全盘 `find /` 和 Chromium 负载，max/`burst:256k` 的吞吐被调度竞争压到 `42.526 MiB/s`，未达到第 6 项的 55 MiB/s；但 RSS 为 `39,452 KiB`（约 38.5 MiB），P99 为 `74,193 ns`（约 `0.074 ms`），因此第 7 项低内存组合 `>=26 MiB/s`、`<=160 MiB`、`<=40 ms` 全部通过，验收器按题面“第 6 项或第 7 项组合择一”判定成功。

在竞争较小的窗口，同一 C++ 内核和尾未闭合重排后的语料再次运行 min/max 验收，max/`burst:256k` 测得 `66.951 MiB/s`、RSS `39,480 KiB`、P99 约 `28 µs`，第 6 项三项同时满足；优化后的较早完整报告也曾测得 `64.756 MiB/s`、RSS `39,444 KiB`、P99 `10,870 ns`。所有已执行的 min/max 四形态运行均满足所选第 7 项低内存组合的保守全模式闸门；性能数值随共享机调度波动，以实际 `work/acceptance/report.json` 和日志为准。

ASan/UBSan 独立构建下 13 个 GoogleTest 全部通过，并对 functional 的 `byte` 与 `burst:256k` 运行完成，无 AddressSanitizer 或 UndefinedBehaviorSanitizer 诊断。

## 8. 验收结果

`tools/acceptance.py` 最近一次完整运行共执行 16 次整流：functional 8 种切分（含 4 个额外任意块）、min 4 种、max 4 种。结果：

- `ledger.jsonl`、`dispatch.jsonl`、`findings.jsonl` 与独立期望清单零业务差异；
- 每个 profile 的四种规定形态三个 JSONL SHA-256 完全一致；
- 所有流和输出均无 `EF BF BD` 替换字符；
- 四类规定形态命令序列相同；
- 性能阈值检查通过，报告写入 `work/acceptance/report.json`；
- `ctest` 13/13 通过。

## 9. 目录

```text
CMakeLists.txt
README.md
docs/PROTOCOL.md
docs/TASK.md
include/railrect/       types.hpp codec.hpp stream_parser.hpp rectifier.hpp output.hpp
src/                    codec.cpp stream_parser.cpp rectifier.cpp output.cpp cli.cpp
tests/                  test_codec.cpp test_parser.cpp test_rectifier.cpp
tools/                  generate_corpus.py acceptance.py run_acceptance.sh
work/corpus/            生成的语料与期望清单（.gitignore 忽略）
work/acceptance/       各形态运行输出与 report.json（.gitignore 忽略）
```
