# AstroNotify/1 天文瞬变通知整流内核 — 协议与验收说明

本工程实现题面要求的“通知流 → 当前有效目标集合”整流内核：任意字节区间
切分下结果一致、撤销/再确认按修订序号净结算、质量类别与字节位置可定位、
中文与转义原样还原、摘要与有效集合同步，并满足撤销时延与吞吐/内存组合
指标。

> 数据说明：该反馈任务为 Prompt-only 作业，平台基线仓库
> `user2879/GSB@e7607b2` 只同步了题面 `README.md`，没有附带通知流与编排
> 清单附件。因此工程内置确定性生成器 `astro_gen`，它在写出 `stream.bin`
> 的同时，用**独立的第二套账本实现**产出编排清单 `manifest.json`（生成器
> 不链接、不调用 `Rectifier`）。`tools/acceptance.py` 以 manifest 为独立
> 核对依据，对同一流跑 8 种切分模式做逐条零差异比对。整流 CLI 本身是通用
> 的，可直接处理任何符合下文线格式的真实流与类别表。

## 1. 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

依赖：C++17 编译器、CMake ≥ 3.16、GoogleTest（本机为 g++ 11.4 / CMake 3.22 /
GTest 1.11）。测试共 20 个用例，覆盖编解码、代理对、逐字节切分等价、
修订仲裁、撤销/重复撤销/再确认、早期撤销待补正、截断台账、过程中回查。

另外在 `-O0 -g` Debug 构建与 `-fsanitize=address,undefined` 构建下
`astro_tests` 均为 20/20 通过且无 sanitizer 诊断（该交叉验证曾捕获并修复
`startBlock` 中 `strtoull` 临时 `string::c_str()` 悬垂指针导致的
Debug 下表头校验失败问题）。Release 干净构建启用
`-Wall -Wextra -Wpedantic -Wshadow` 时零警告。

一键全量验收（构建 + 单测 + 生成三类语料 + 162 项检查）：

```bash
tools/run_acceptance.sh
# 或仅跑 Python 验收（二进制已构建时）：
python3 tools/acceptance.py
```

报告写入 `work/acceptance/report.json`，失败时脚本以非零退出码结束。

## 2. 线格式 AstroNotify/1

流是 UTF-8 字节序列，以 LF（`0x0A`）分行，容忍行尾 CR。空行忽略。所有
偏移都是相对流首字节的 0-based 字节偏移，与读取切分方式无关。

一份连写通知是一个块：

```text
ASTRO|1|<doc_id>|<kind>|<target_id>|<revision>|<category_or_reason>|<issued_at>
<key>=<escaped-value>
...
END|<doc_id>
```

- `kind` 取值：`CAND`（候选完整快照）、`REV`（修订完整快照）、
  `CANC`（撤销控制记录，无字段体，第 7 段为撤销理由类别）、
  `CONF`（再确认完整快照）。
- `CAND/REV/CONF` 携带完整字段快照与整数 `revision`；`CANC` 的
  `revision` 是该撤销标记的序号。
- 第 7 段对快照类通知是**声明候选类别**，对 `CANC` 是**撤销理由类别**
  （如 `DATA_QUALITY`、`SCHEDULE_CONFLICT`），两套词表互不混用。
- 字段值转义：`\\` `\"` `\n` `\r` `\t`，以及 `\uXXXX`；高代理项后必须
  紧跟低代理项并合成 U+10000–U+10FFFF 的 UTF-8。明文多字节 UTF-8 原样
  保留。解析器从不生成 U+FFFD。
- 块在流末尾缺少 `END`（或新头到来仍未闭合）时记为
  `TRUNCATED_TARGET` 发现项并在目标账本中保留，绝不静默丢弃。

解析器 `StreamParser` 只保留当前未完成行与当前块；喂入任意字节区间
（包括切在多字节字符、转义序列、代理对中间）都会在下次喂入时重组。

## 3. 净结算状态机

每个目标维护当前视图与三个仲裁量：当前生效快照修订 `field_revision`、
撤销标记修订 `cancel_revision`、是否已有快照。

| 当前状态 | 事件 | 结算 |
| --- | --- | --- |
| 未知 | `CAND/REV/CONF` | 取快照 → `ACTIVE`，可下发 |
| `ACTIVE` | `CANC` | 立即 → `REVOKED`，不可下发，记录一次退出时延样本，摘要同步移除；`last_effective_revision` 锁定为撤销前生效修订 |
| `REVOKED` | 再次 `CANC` | 记 `DUPLICATE_REVOKE`，不重复产生退出样本；理由取最新非空值，`cancel_revision` 取 max |
| `REVOKED` | `CONF` 且 `revision > cancel_revision` | 用新快照提升 → `ACTIVE`，清空撤销理由 |
| `REVOKED` | 其它通知 / 过期 `CONF` | 记 `POST_REVOKE_NOTICE_IGNORED`，终态不变 |
| 任意 | 快照 `revision < field_revision` | 记 `LATE_REVISION_IGNORED`，不覆盖高序号取值 |
| 未知（撤销先到） | `CANC` | → `PENDING_CORRECTION`，始终不可下发，记 `EARLY_REVOKE_PENDING` 与 `pending_since_offset` |
| `PENDING_CORRECTION` | `CAND/REV` | 附加原结果字段供回查，但仍 `PENDING_CORRECTION`、不可下发 |
| `PENDING_CORRECTION` | 新 `CONF` 且 `revision > cancel_revision` | → `ACTIVE`（待补正结束，`pending_since_offset` 清零） |
| `PENDING_CORRECTION` | 过期 `CONF` 等 | 记 `PENDING_CORRECTION_UNRESOLVED`，保持待补正 |
| `TRUNCATED` | 同 ID 后续完整块 | 以新快照取代截断台账并进入正常结算 |

关键不变量：

- 终态 `REVOKED/PENDING_CORRECTION/TRUNCATED` 的目标
  `dispatchable=false`、`valid=false`；只有 `ACTIVE` 且可下发的目标进入
  类别计数。
- 撤销退出在 `END|<doc>` 末字节所在行被处理的同一同步调用内完成状态翻转
  并写入时延样本，不是整流结束后才移除。
- 回查 `lookup(id)` 在整流过程中任意时刻可用；从未出现的 ID 返回
  `status=UNKNOWN, known=false` 的显式记录（非空结果）；已撤销目标返回
  最后一次生效修订号与理由。

## 4. 质量类别与摘要

每个快照目标的 `quality_class`：

- `EMPTY_FIELD`：存在空值字段，或整块没有任何字段行；发现项带
  `offset`/`field_offset` 精确定位（空值字段为值起始偏移与行起始偏移；
  零字段块为块起始偏移）。
- `SINGLE_FIELD`：恰好一个非空字段；定位到该行与值位置。
- `TRUNCATED_TARGET`：未遇 `END` 的块；定位块起始与流尾偏移。
- `OK`：其余。

类别表由 `--categories file`（每行一个，`#` 注释）给出。快照声明类别命中
词表则原样作为摘要类别；空类别或未知类别统一归入显式桶 `其他`，并产生
`UNKNOWN_CATEGORY` 发现项，但目标不被丢弃。`summary.json` 每次从当前
目标状态重算，因此类别计数与 `effective.jsonl` 天然同步。

## 5. CLI 与输出契约

```bash
astro_rectify <stream> <out_dir> [mode] [--categories cats.txt] [--query ID]
```

`mode`：

- `byte`：逐字节喂入（最极端切分）；
- `bytes:<n>`：每次恰好喂 n 字节（如 `bytes:1`、`bytes:37`）；
- `chunk:<KiB>`：按 KiB 定长切块（默认 `chunk:1024`）；
- `full`：整文件一次读入喂入（突发大块）。

输出文件：

- `effective.jsonl`：每个出现过的目标一行，字段含
  `target_id, declared_category, category(摘要桶), revision,
   last_effective_revision, status, known, valid, dispatchable,
   quality_class, revoke_reason, first_offset, last_offset,
   pending_since_offset, fields[{key,text,line_offset,value_offset}]`。
  `text` 是转义还原后的原文逻辑值（中文/emoji 为真实 Unicode）。
- `summary.json`：各状态计数与 `categories[{category,count}]`（按类别排序）。
- `findings.jsonl`：全部质量/仲裁/异常发现
  `{category,target_id,detail,offset,field_offset}`。
- `latencies.jsonl`：每次 `ACTIVE→REVOKED` 退出一个样本
  `{target_id,doc_id,reason,end_offset,revision,latency_ns}`；
  重复撤销不产生新样本。
- `metrics.json`：字节数、通知数、目标数、发现数、整流窗口秒数、
  `throughput_mib_per_s`、`peak_rss_kib`（读 `/proc/self/status` 的
  `VmHWM` 峰值常驻）、时延分位（min/p50/p95/p99/max）。
- `--query ID` 额外把该 ID 的当前 `TargetView` JSON 写到 stdout。

`astro_gen <stream_path> <manifest.json> <categories.txt>
        [functional|standard|large] [seed]` 生成语料与独立清单。

## 6. 指标口径

- 吞吐：`metrics.throughput_mib_per_s = bytes / 1048576 / rectify_seconds`，
  计时窗口从开始喂流到 `finish()` 结束（含读入与解析结算，不含结果文件
  序列化）。验收脚本另测含进程启动与全部落盘的 wall 吞吐作旁证。
- 撤销退出时延：在解析到撤销块 `END` 行末时打 `steady_clock` 时间戳，
  `apply()` 内完成状态翻转后计算差值，即“撤销记录末字节被处理 → 可下发
  集合更新”的内核时延。验收对每种切分模式从 `latencies.jsonl` 独立重算
  P95（最近秩）与 Max。
- 内存：进程 `VmHWM`（峰值 RSS，KiB）。

## 7. 验收结果（本机实测，Seed 固定可复现）

`tools/acceptance.py` 对三个语料 × 8 种切分模式共 24 次整流，并对
44 个探针 ID 做 `--query` 比对，共 162 项检查全部通过：

| 语料 | 字节 | 通知文档 | 目标 | 撤销退出样本 | 发现项 |
| --- | ---: | ---: | ---: | ---: | ---: |
| functional | 5,260 B | 37 | 19 | 6 | 15 |
| standard | 8.09 MiB | 1,230 | 704 | 220 | 264 |
| large | 20.39 MiB | 3,269 | 1,904 | 566 | 634 |

- 每种模式下 `effective.jsonl` 与独立 manifest 的目标集合、全部标量字段、
  字段原文与四个偏移逐值一致，差异目标数 0；`summary`、`findings`
  （四元组多重集）、`latencies` 结构序列（目标/文档/理由/末偏移/修订）
  完全一致。
- 全部输出与语料/manifest 字节扫描 U+FFFD（`EF BF BD`）计数为 0。
- 所有模式撤销时延 P95 ≤ ~2.2 µs、单次 Max ≤ ~278 µs
  （阈值 P95 ≤ 120 ms、Max ≤ 400 ms，裕量极大）。
- large / `chunk:1024` 性能组合实测（多次运行区间）：吞吐约 149–200
  MiB/s，`VmHWM` 约 39–45 MiB，同时满足组合 A
  （≥24 MiB/s 且 ≤192 MiB）与组合 B（≥14 MiB/s 且 ≤96 MiB）；
  连 `byte` 逐字节模式也有约 40–44 MiB/s、约 39 MiB RSS。
- functional 显式覆盖：空值字段/零字段、单字段、末尾整体截断、中文明文与
  `\uXXXX`/代理对/反斜杠换行转义、高低修订乱序与迟到低序、撤销/重复撤销
  /撤销后再确认/再确认后再撤销、撤销先到+原结果+新再确认、早期撤销未补正、
  过期再确认、未知 ID 撤销、已知/未知/空类别、中文目标 ID 与 emoji。

报告原始数据：`work/acceptance/report.json`（每次验收重生成）。

## 8. 目录

```text
include/astro/   codec.hpp json.hpp rectifier.hpp stream_parser.hpp
src/             codec.cpp rectifier.cpp stream_parser.cpp
                 cli_rectify.cpp generator.cpp
tests/           test_codec.cpp test_rectifier.cpp test_stream.cpp
                 test_midstream.cpp
tools/           acceptance.py run_acceptance.sh
docs/            PROTOCOL.md
CMakeLists.txt
```
