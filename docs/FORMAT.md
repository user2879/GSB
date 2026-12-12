# 输入与输出格式

## 1. 台账

### 1.1 分隔符与编码

支持 UTF-8 文本、CRLF/LF 行尾、`#` 注释行和空行。分隔符按首个非空数据行自动识别：逗号、制表符、分号、竖线；若均未出现则按连续空白切分。

### 1.2 推荐表头

```text
transect_id,region_id,voyage_id,live_coral,algae,bare_substrate,sand,other,area,effort,resurvey
```

| 字段 | 含义 | 必需 |
|---|---|---|
| `transect_id` | 样带标识 | 是 |
| `region_id` | 海域标识 | 是 |
| `voyage_id` | 航次标识 | 是 |
| `live_coral` | 活珊瑚计数 | 是 |
| `algae` | 藻类计数 | 是 |
| `bare_substrate` | 裸底计数 | 是 |
| `sand` | 砂计数 | 是 |
| `other` | 其他计数 | 是 |
| `area` | 勘测面积 | 是 |
| `effort` | 调查努力量 | 是 |
| `resurvey` | 复测标记 | 建议 |

计数和面积为非负有限数值；努力量为非负有限数值。复测标记接受：

- 复测：`1/true/t/yes/y/resurvey/repeat/r/是/复测/重测/重复`
- 初测：`0/false/f/no/n/original/initial/o/否/初测/未复测`
- 缺失：空值或未知文本。记录仍参与覆盖合并，但被标为质量缺口。

中文表头及常见英文别名均可，例如 `样带标识`、`海域标识`、`航次编号`、`活珊瑚`、`藻类`、`裸底`、`砂`、`其他`、`勘测面积`、`调查努力量`、`复测标记`。

### 1.3 无表头

无表头时必须至少给出 11 列，顺序固定为：

```text
transect region voyage live algae bare sand other area effort resurvey
```

## 2. 覆盖比例参考清单

### 2.1 宽表

```text
transect_id,region_id,voyage_id,live_coral_ratio,algae_ratio,bare_substrate_ratio,sand_ratio,other_ratio
```

`voyage_id` 留空、写 `*` 或 `ALL` 时，参考值视为样带整体值；只有 `region_id` 时视为海域整体值。比例可为 `0..1` 小数；若表头含 `pct/percent/百分` 或文件中出现大于 1.5 的数值，则整表按百分数除以 100。

### 2.2 计数表

可将 `*_ratio` 换成 `live_coral_count`、`algae_count` 等并附 `area`。工具用 `count/area` 计算参考比例；面积缺失或为零时用五类计数和。

### 2.3 长表

```text
transect_id,region_id,voyage_id,category,ratio
```

`category` 接受 `live_coral/coral/活珊瑚`、`algae/藻类`、`bare_substrate/裸底`、`sand/砂`、`other/其他`。

## 3. 可沿用结论清单

```text
transect_id,region_id,decision,reason
```

裁定别名：

- `可沿用`：`可沿用/reusable/retain/keep/stable/usable/true/yes/1`
- `须追加样带`：`须追加样带/需追加/补采/supplement/resample/add/monitor/false/no/0`
- `结论不可用`：`结论不可用/不可用/unusable/invalid/reject/replace`

若文件只有样带 ID（或只有 `transect_id,region_id`），则视为“可沿用样带清单”；未列入者按不可沿用参与二分类审计。

## 4. 合并字段与处置

| 处置 | 触发 | 数值口径 |
|---|---|---|
| `count_sum_repaired` | 五类计数和大于零且不等于勘测面积 | 有效面积改为五类计数和 |
| `zero_area_repaired` | `area == 0` | 有效面积优先取 `effort`，再退到 `1` |
| `all_zero_retained` | 五类计数全零 | 保留为零覆盖；若面积大于零则不当作计数和异常 |
| `resurvey_flag_missing` | 复测标记空或无法识别 | 覆盖计数保留，质量标记为缺口 |
| `duplicate_submission` | 完全相同的样带/航次/五类计数/面积/努力量/标记再次出现 | 第二次起不进入任何合计；海域仅作归属核验 |
| `invalid_record` | 标识缺失、计数/面积/努力量为负或非数值 | 显式列入未纳入统计 |

同一个异常记录可能带多个标记，因此分项计数可以重叠，但“异常记录数”只按记录计一次。

## 5. 输出 CSV

### 5.1 `transect_coverage.csv`

主要字段：

- `decision` / `decision_code`：中文裁定与英文机器码。
- `in_region_total`：是否进入海域数值合计。零面积和修复记录仍为 `1`；完全没有可用记录时为显式未纳入。
- `inclusion_note`：有效面积、修复和全零保留口径。
- `missing_vs_decline_note`：区分“观测缺失”和“完整轮次真实变化”。
- `observed_voyages / expected_voyages / missing_voyage_count / missing_voyages`：轮次完整性。
- `unique_records / duplicate_records / strict_records / anomaly_records`：质量计数。
- `<category>_ratio / _lo90 / _hi90`：五类覆盖及九成区间。
- `first_last_live_change / max_pair_composition_l1 / live_range / directional_change / directional_detail / trend_severity`：方向性变化依据。
- `effort_mean / effort_min / effort_ratio / round_coverage`：追加清单触发依据。

### 5.2 `region_coverage.csv`

包含海域五类覆盖及九成区间、海域裁定、纳入样带数、可沿用/追加/不可用样带数及口径说明。

### 5.3 `voyage_coverage.csv`

逐样带逐航次列出实际观测与缺失航次。缺失航次的比例字段为 `NA`，不会被误写为 `0`。

### 5.4 `supplement_plan.csv`

每个需追加样带至少一条记录；若有整航次缺测，则为每个缺失航次单列一条。每条均带：

- `trigger_category` 与 `reason`
- `effort_mean`、`effort_min`
- `round_coverage`、`missing_voyages`
- `priority`：`P0` 不可用/强方向变化，`P1` 缺测或单航次，`P2` 其他稳定性不足

### 5.5 `dispositions.csv`

逐样带、逐航次列出重复、计数和修复、零面积补足、全零保留和复测标记缺失的计数与固定策略。

## 6. `summary.json`

主要块：

- `records`：总量、纳入比例、严格质量比例和各类处置总量。
- `coverage`：越界类别值、越界样带、零面积消失样带、处置敏感性样带。
- `decisions`：三类裁定数量与两个零混淆硬指标。
- `range_invariance`：整批与分批的比例差、裁定差。
- `coverage_reference_audit`：参考比例比较数与最大/平均相对偏差。
- `decision_reference_audit`：精确/二分类一致率和“复核追加却被判不可用”计数。
- `three_case_consistency`：缺测/单航次、重复报送、处置异常与复核清单的逐类一致数。
- `calibration`：是否校准、模式与所选保守阈值。
- `resources`：内部端到端耗时和 `getrusage` 峰值 RSS。
- `acceptance_checks`：各验收界限的布尔结果。

## 7. 错误与退出码

- `0`：诊断完成。是否全部验收达标请看 `summary.json`。
- `2`：参数、文件读取或格式错误。
- `3`：使用 `--strict-exit` 且至少一项验收界限未达标。
