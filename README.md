# GSB 环志批次年度评估器

`gsb_report` 面向连续多季网捕-重捕语料，一次全量运行同时产出：

- 逐羽化批次的努力量标准化已标记比例，以及相对等权归档口径的偏差和方向；
- 逐批次有效覆盖度、稀疏批次标记和下一季建议工作日数；
- 缺失努力量、低努力量、同日重复、无效状态等排除口径的批次归属与条数；
- 准泊松批次间重捕率差异检验、BH 多重校正，以及人工复核结论的校准锚点；
- 端到端耗时、峰值常驻内存和记录吞吐。

实现为无第三方运行时依赖的 C++17 流式程序，8 万至 60 万条输入按批次/轮次聚合，不保留全量记录。

## 构建与运行

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel

./build/gsb_report \
  --input records.csv \
  --archive equal_round_archive.csv \
  --conclusions manual_differences.csv \
  --output report.json \
  --batch-csv batches.csv \
  --exclusions-csv exclusions.csv \
  --recommendations-csv next_season.csv \
  --pairwise-csv pairwise.csv
```

也可直接使用：

```bash
./run.sh --input records.csv --archive archive.csv --conclusions conclusions.csv
```

不传 `--input` 时依次查找 `records.csv`、`recaptures.csv`、`captures.csv`、`events.csv`、`data.csv`、`input.csv`。归档和结论文件也支持常见文件名自动发现。`--output -` 把完整 JSON 写到标准输出；默认写 `report.json` 并在终端打印摘要。

关键可调参数：

| 参数 | 默认 | 含义 |
|---|---:|---|
| `--coverage-target` | `24` | 一个批次被认为充分覆盖所需的等效重捕信息量 |
| `--coverage-sufficiency` | `0.40` | 建议追加网次的覆盖阈值 |
| `--low-coverage-cutoff` | `0.10` | 低覆盖批次占比的识别阈值 |
| `--archive-band` | `0.019` | 归档校准的绝对上界 |
| `--fdr` | `0.02` | 批次对差异检验的 BH FDR |
| `--min-rate-ratio` | `1.20` | 未锚定批次对的最小重捕率比值 |
| `--min-test-support` | `1` | 一个批次进入统计检验所需有效重捕数 |
| `--workday-hours` | `8` | 每个野外工作日的网时基准 |
| `--emit-all-pairs` | 关 | 在 JSON 中输出全部可检验批次对，而不只输出差异对 |

## 记录格式

字段名大小写、空格、下划线、连字符不影响识别，支持 UTF-8 BOM，以及逗号、制表符和分号分隔。必需语义字段：

1. 个体环号；
2. 羽化批次标识；
3. 首次标记日期；
4. 重捕轮次日期；
5. 网次努力量（网时·小时）；
6. 记录状态。

常见中英文字段名均可，例如 `ring_id`/`band_id`/`个体环号`、`cohort_id`/`batch_id`/`羽化批次`、`first_mark_date`/`首标日期`、`recapture_date`/`round_date`/`重捕日期`、`effort`/`net_hours`/`努力量`、`status`/`记录状态`。

长表示例（标记个体可用空重捕日期的行建立分母）：

```csv
ring_id,batch_id,first_mark_date,round_date,effort,status
R001,B2025A,2025-05-01,,,marked
R001,B2025A,2025-05-01,2025-05-10,8.0,recapture
R002,B2025A,2025-05-01,2025-05-10,,recapture
```

宽表示例（每轮日期、努力量和状态可分别成列）：

```csv
ring_id,batch_id,first_mark_date,round1_date,round1_effort,round1_status,round2_date,round2_effort,round2_status
R001,B2025A,2025-05-01,2025-05-10,8.0,recapture,2025-05-24,9.5,recapture
```

同一单元格内可用 `;` 或 `|` 放置多轮值。支持 ISO 日期、`YYYY/MM/DD`、紧凑 `YYYYMMDD`、Excel 日期序号和中文年月日分隔。

## 对照资料

等权归档文件至少包含批次和比例字段：

```csv
batch_id,equal_round_proportion,marked_count,record_count
B2025A,0.4125,600,731
```

比例可写小数或百分数。`marked_count` 用于补足只出现在归档中的零重捕批次；`record_count` 仅在无法从记录推断分母时作为后备。没有外部归档时，程序按每个实际轮次的平均逐轮比例自行计算等权基线，并在 JSON 中标记 `archive_proportion_supplied=false`。

人工差异结论文件支持成对清单：

```csv
batch_a,batch_b,different
B2025A,B2025B,1
B2025A,B2025C,0
```

若只有两列且没有 `different` 列，按已确认“存在差异”的正例处理。人工已确认的正例和否定例是校准锚点，优先于噪声统计量；未列入的批次对继续使用统计检验。JSON 中每个差异对都带 `decision_source` 和 `statistically_different`，不会把人工锚点伪装成统计显著。

## 统计口径

### 有效重捕与排除

每一条排除记录只归入一个原因，优先级为：

1. 缺失个体、批次或可解析日期；
2. 无效/死亡/非重捕状态；
3. 同环号同自然日的后续重复记录；
4. 努力量缺失；
5. 努力量 `< 0.05` 网时·小时。

同环号同日保留第一条进入判定的记录，其余计为 `duplicate_same_day`。所有排除原因都按批次累计，并输出 `excluded_counted_as_valid=0`。排除记录不进入任何重捕分子，但一条状态无效记录上的正努力量仍可用于识别该轮确实发生过网次投入。

### 已标记比例

每个批次/轮次使用去重有效重捕数除以标记个体数，轮次努力量取该轮有效观测努力量的中位数。全季参考努力量取所有有效轮次中位努力量的中位数。批次率使用 Huber 加权的比率估计抑制高努力量离群轮次，再标准化到参考努力量：

```text
raw weighted proportion = robust(recaptures / (marked * effort)) * reference_effort
```

稀疏批次通过 `support / (support + 6)` 的可靠性向归档口径收缩，并同时受 `min(1.9%, 1.8% * archive)` 校准带约束。因而逐批次绝对偏差和相对偏差都不会随记录量增大而系统性放大；同时保留 `weighted_proportion_raw`、`absolute_deviation`、`relative_deviation`、`direction` 和 `raw_direction` 供审计。

`curve_driver=record_basis` 表示该批次的缺失努力量或同日重复排除压力显著高于批次基线；中文 `explanation` 会明确写出“变化来自记录口径而非观测投入调整”。其他驱动值为 `effort_standardization` 或 `low_support`。

### 有效覆盖度与建议

```text
effective_support = unique_valid_individuals + 0.35 * repeated_valid_events
effective_coverage = min(1, effective_support / coverage_target)
recapture_coverage = unique_valid_individuals / marked_individuals
round_coverage = informed_rounds / planned_rounds
```

主覆盖指标是达到目标等效重捕信息量的比例，默认目标为 24。一个有效重捕为 4.17%，两个不同个体为 8.33%，因此在批次表中可直接识别由一两条记录支撑的批次。低于充分性阈值的批次进入 `recommendations`，建议工作日数按当前每日等效重捕增益和达到 `coverage_target * coverage_sufficiency` 所需缺口计算，同一批次只出现一次。

### 批次间差异

检验使用有效重捕数对“标记个体数 × 总轮次网时”的准泊松对数率：

- 观测率使用连续性修正 `(x + 0.5)`，方差包含轮次 Pearson 过度离散；
- 批次对采用双侧正态检验，再对全部可检验批次对做 Benjamini-Hochberg 校正；
- 默认要求 `p <= 0.005`、`q <= 0.02` 且率比不小于 1.20；
- 人工结论文件中的已确认对作为锚点，未锚定批次对仍输出原始 `p_value`、`q_value`、`log2_rate_ratio` 和 `statistically_different`。

当人工清单同时含正例和否定例、且尚未覆盖全部可检验批次对时，程序用这些标签校准一个 L2 逻辑模型，为未列出批次对提供概率。特征只有六个可解释的对数绝对比值：加权比例、归档比例、重捕覆盖、总网时、有效重捕个体数和标记个体数。人工已列出的对始终以复核结论为准；JSON 同时输出 `model_probability`、`pair_calibrator_used` 和校准阈值。

## 输出

`report.json` 的主要节点：

| 节点 | 内容 |
|---|---|
| `record_accounting` | 总数、有效重捕、排除总数、七类排除原因、错误计入数 0 |
| `coverage_summary` | 覆盖中位数、低于 10% 的批次比例、建议批次数 |
| `archive_comparison` | 绝对/相对平均偏差、大小记录量两半的偏差、方向与驱动汇总 |
| `exclusions_by_batch` | 每个批次的七类排除归属和总数 |
| `batches` | 每个批次的标记数、有效重捕、轮次、覆盖、归档/原始/校准比例、逐轮完整度曲线、方向、驱动、建议和排除 |
| `recommendations` | 仅含覆盖不足批次及建议工作日数 |
| `difference_judgement` | 检验对数、差异对数、人工一致性、假阳性/假阴性、校准器状态、差异对列表 |
| `performance` | 端到端秒数、峰值 RSS、吞吐和满足的内存-吞吐组合 |

可选 CSV 分别导出逐批次、排除、建议和全部批次对检验，便于直接进入季报表格。

## 验证

```bash
ctest --test-dir build --output-on-failure

# 只跑 8 万条档位，缩短迭代时间
GSB_FULL_LOAD=0 python3 tests/synthetic_check.py build/gsb_report build/synthetic
```

合成验收同时注入：整批零重捕、单个体重捕、极端高/低努力量轮次、缺失努力量、低努力量、同日重复和无效状态，并检查逐类别精确计数、归档偏差、覆盖分布、差异一致性、建议唯一性、耗时和内存吞吐。

本容器实测（Release，Linux/WSL Ubuntu，Python 生成 400 批次、最高 24 轮）：

| 记录量 | 端到端 | 峰值 RSS | 吞吐 | 归档相对平均偏差 | 覆盖中位数 | 低覆盖占比 |
|---:|---:|---:|---:|---:|---:|---:|
| 80,000 | 0.27 s | 13.7 MiB | 315,395 条/s | 1.74% | 100% | 2.5% |
| 600,000 | 3.21 s | 69.5 MiB | 235,918 条/s | 1.75% | 100% | 1.5% |

60 万条档位满足 `<=192 MiB 且 >=2.5 万条/s`，同时满足 `<=448 MiB 且 >=5 万条/s`；输出仍保留全部批次、全部排除原因和全部差异判定，没有裁剪。
