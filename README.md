# gage_rr：量具重复性与再现性批量回放

`gage_rr` 是一个 C++17、本地运行、确定性输出的 Gage R&R 分析器。它读取按到达顺序累积的
量具研究记录，输出每个 `操作者 × 工件` 组的重复性、组间再现性、总变差、可信状态、需重测
清单，以及全部研究结束后的跨研究放行汇总。

实现不依赖网络、数据库或外部服务。单研究 2000 条记录时进程峰值常驻内存约 5 MiB。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

GoogleTest 存在时会构建 `gage_rr_tests`；没有 GoogleTest 时仍会构建主程序。生成的命令为
`build/gage_rr`，另有同内容的 `build/gage-rr` 别名。

完整端到端验收（会生成正常、单次、恒定、缺组、离群、500 条、2000 条及回放样本）：

```bash
python3 scripts/acceptance.py --binary build/gage_rr --out-dir artifacts/acceptance
```

## 命令行

```text
gage_rr --input RECORDS [--reference ARCHIVE] [--output RESULT.json]
gage_rr RECORDS [--format json|csv] [--compact]
gage_rr --input RECORDS --replay-prefix N
gage_rr --input RECORDS --snapshots --snapshot-output PREFIXES.ndjson
```

常用参数：

- `--input/-i PATH`：测量记录文件；`-` 表示标准输入。
- `--reference/--archive PATH`：可选归档评定文件，用于独立偏差核对。
- `--output/-o PATH`：结果文件；默认写标准输出。
- `--format json|csv`：默认 JSON。CSV 为逐组明细，研究值在每行重复。
- `--replay-prefix N`：只分析最先到达的前 N 条，验证在线边界。
- `--snapshots`：按前缀输出 NDJSON 快照；配合 `--snapshot-every N` 或
  `--snapshot-at 10,25,100`。
- `--no-missing-inference`：关闭缺组补齐。
- `--no-outlier-detection`：仅用于对照，不建议生产使用。

退出码：`0` 成功，`2` 参数/输入错误，`3` 输出文件错误。

## 输入格式

测量记录至少五列，默认顺序如下：

```text
study_id, operator_id, part_id, repeat_id, value
```

CSV、TSV、管道符、分号和空白分隔均可；首行可以是表头，也可以是纯数据。常见别名（如
`run`、`appraiser`、`workpiece`、`trial`、`measurement`）会被识别。空行及 `#`、`//`、
`%` 注释被忽略。示例：

```csv
study_id,operator_id,part_id,repeat_id,value
S1,A,P1,1,10.00
S1,A,P1,2,10.20
S1,B,P1,1,10.50
```

归档评定文件为可选的六列：

```csv
study_id,operator_id,part_id,repeatability,reproducibility,total_variation
S1,A,P1,0.1414,0.3536,7.1060
```

也支持只有 `study_id,total_variation` 的研究级归档。归档值只用于计算并报告偏差，
不会替代或回填分析结果。若同一研究内的归档总变差随组变化，程序会识别为逐组总变差并
改用组级核对；同一研究内总变差一致时按研究级核对。

## 统计口径

### 正常组

一个组是 `操作者 × 工件`。正常组必须满足：至少两次重复、重复值并非常量、且没有检出
高侧离群重复值。

- 组内重复性：该组干净重复值的样本标准差（分母 `n-1`）。
- 组间再现性：同一工件下，各正常组均值的样本标准差。只有单个正常组时为 `0`。
- 组总变差：`sqrt(组内重复性² + 组间再现性²)`。

同时输出稳健加性模型口径，便于计量审计：

- `model_reproducibility`：该组的操作者效应与操作者×工件交互效应合成值。
- `operator_effect`、`interaction_effect`：加性模型估计。
- `bias_from_part_center`：该组均值相对同工件中心的位置偏差。

### 研究级变差

研究级仅在至少存在一个可判正常组时给出，否则为 `null`：

- `repeatability`：正常组组内方差的自由度加权池化，开方得到。
- `reproducibility`：稳健加性模型的 `sqrt(操作者方差 + 交互方差)`。交互项使用经验贝叶斯
  收缩，避免把单次测量噪声当成真实交互。
- `part_variation`：工件效应方差。
- `between_group_variation`：同工件正常组均值标准差在研究内的均方根。
- `total_variation`：`sqrt(repeatability² + reproducibility² + part_variation²)`。

缺组通过未观测的 `操作者 × 工件` 单元显式补齐。加性效应只使用实际观测单元；单个操作者
整件缺测不会把操作者均值按不同工件集合直接比较，因此不会成倍放大组间差。

## 边界状态

| 状态 | 触发条件 | 数值结论 | 放行 |
| --- | --- | --- | --- |
| `NORMAL` | 正常组 | 完整 | 是 |
| `INDETERMINATE_SINGLE_REPEAT` | 只有一次重复 | `null` | 否 |
| `LOW_CONFIDENCE_CONSTANT` | 重复值恒定，零宽 | `null` | 否 |
| `RETEST_OUTLIER` | 检出高侧离群重复 | 保留组与证据，状态不判正常 | 否 |
| `MISSING` | 交叉设计中的未观测单元 | `null` | 否 |

单次与恒定组不会输出 `0` 宽结论，因而不会与同工件的正常组冲突。任何非 `NORMAL` 组都不能
进入直接放行集合。

离群规则不是简单的小样本 z 检验：候选读数还必须相对同工件其余组的稳健离散度满足明确
物理隔离。离群值从变差估计中鲁棒降权，但整个组仍保留在结果和 `retest_list` 中，并给出
`outlier_repeat_count`、`outlier_repeat_ids`、`outlier_values` 和
`OUTLIER_REPEAT` 依据。

当研究全部观测组均为单次或恒定组时，研究状态为 `E_INDETERMINATE`，总变差字段保持
`null`，不会静默发布整体数值。

其他研究级状态：全部组可直接放行为 `OK`；任意最终组需要重测（单次、恒定、离群或缺组）
为 `E_RETEST_REQUIRED`；尚未完成的前缀为 `E_PROVISIONAL_PREFIX`。即使研究仍给出了可用的
整体变差，`E_RETEST_REQUIRED` 也不会被弱化成 `OK`。

## 增量回放与漂移

`--snapshots` 与基于完整文件的 `--replay-prefix` 会保留完整文件的工件末条位置和操作者
集合作为回放提示。前缀输出因此区分：

- `FINAL`：该工件的完整文件末条已经进入前缀，且该工件在完整文件中出现过的全部操作者
  都已在前缀出现；正式数值可发布且不会再被后续记录改变。
- `PROVISIONAL`：组的工件仍开放；估计值只出现在 `provisional` 对象中，正式
  `repeatability`、`reproducibility`、`total_variation` 为 `null`，且禁止放行。

若只给程序一个被外部截断、且不含完整文件提示的文件，则不会猜测“下一条是否还会到来”：
所有组均为 `PROVISIONAL`。因此正式结论一旦给出就与最终结果逐位一致；尚未稳定的早期估计
不会作为可执行结论泄漏。

## 输出要点

顶层 JSON 包含 `studies`、`release_summary`、`warnings`；指定归档时还包含
`reference_comparison`。每个研究包含：

- `status` 与 `business_codes`；
- `group_counts`：观测、预期、正常、不可判、低可信、离群和缺组数量；
- `variation`：研究级变差，无法判定时全为 `null`；
- `groups`：逐组状态、稳定性、数值、离群证据和原因类别；
- `retest_list`：按 `操作者×工件` 定位的重测对象及依据；
- `indeterminate_group_ids`、`low_confidence_group_ids`。

`release_summary` 按操作者与工件跨研究汇总。同一键只要在任一研究出现单次、恒定、离群、
缺组或暂定状态，汇总放行即为 `false`。

## 实测验收

本机 Linux / g++ 11.4 / Release 构建下，`scripts/acceptance.py` 的最近一次结果：

- 500 条正常研究：约 `7–13 ms`；正常组重复性与组间再现性偏差中位数均为 `0%`，总变差
  相对偏差约 `0.21%`，达到第 5 条第一档（`≤15 ms / 8% / 10%`）。
- 10 条最小正常研究：总变差偏差约 `2.5%`。
- 单操作者整件缺测研究：总变差偏差约 `0.63%`。
- 含单个远高读数研究：总变差偏差约 `8.9%`；离群组留在重测清单且离群条数为 `1`。
- 正常、缺组、离群研究的逐记录快照：正式结论漂移违规数为 `0`，超限研究占比 `0%`。
- 2000 条研究：约 `20 ms`，峰值常驻内存约 `5.1 MiB`，低于 96 MiB。
- 全部研究放行错判数为 `0`；全不可判研究正确输出 `E_INDETERMINATE`。

机器可读结果见 `artifacts/acceptance/report.json`（运行验收脚本后生成）。
