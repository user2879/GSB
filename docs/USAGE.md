# 使用与口径说明

## 1. 输入

### 1.1 批次记录

批次文件可以是 JSON Lines（每行一个对象）、顶层 JSON 数组，或包含
`batches`/`records`/`entries`/`items` 数组的包装对象。解析是流式的：
`accepted_values` 在读取后立即折算为充分统计量，不会把整批大数组复制到报告对象。

核心字段如下。除 `batch_id` 外均有默认值；别名用于兼容中英文和常见的 camelCase
字段名。

| 字段 | 含义 | 默认 | 常见别名 |
|---|---|---:|---|
| `batch_id` | 批次唯一标识，要求非空且不可重复 | 无 | `batchId`, `id`, `batch`, `record_id` |
| `subject_group` | 被试分组编码 | `unknown` | `group`, `group_id`, `group_code` |
| `round` | 测试轮次 | `0` | `trial_round`, `test_round`, `iteration` |
| `proposal_scale` | 提议分布尺度档 | `1.0` | `scale`, `scale_bucket`, `proposal_sd` |
| `target_shape` | 目标密度形状参数 | `1.0` | `shape`, `density_shape`, `shape_parameter` |
| `requested_samples` | 请求抽样次数 | `0` | `requested`, `requests`, `n_requested`, `attempts` |
| `accepted_values` | 被接受听阈数值数组 | `[]` | `accepted`, `samples`, `accepted_thresholds` |
| `accepted_values_file` | 外置数值文件；仅当内嵌数组为空时读取 | 无 | `samples_file`, `values_file` |
| `accepted_count` | 记录中声明的接受次数，只用于一致性标记 | 无 | `acceptance_count`, `n_accepted` |
| `domain_min` / `domain_max` | 该批定义的听阈定义域覆盖值 | 配置值 | `threshold_min`, `threshold_max` |

`accepted_values_file` 可以是空白、逗号或分号分隔的数值文本，也可以含 `[`、`]`。
相对路径相对于批次文件所在目录解析。

示例：

```json
{"batch_id":"B01","subject_group":"G1","round":1,"proposal_scale":1.5,
 "target_shape":2.0,"requested_samples":50000,
 "accepted_values":[0.0,42.5,48.1,55.3,120.0]}
```

### 1.2 核定清单

清单同样支持 JSON Lines、JSON 数组、包装数组，以及 `batch_id -> 记录` 的映射。
已知字段包括：

| 字段 | 含义 | 常见别名 |
|---|---|---|
| `batch_id` | 对应批次标识 | `batchId`, `id`, `batch_key` |
| `accepted_count` | 核定接受次数 | `acceptance_count`, `n_accepted` |
| `acceptance_rate` | 核定接受率 | `rate`, `accept_rate` |
| `center` | 核定中心量 | `mean`, `median`, `central_estimate` |
| `interval_low` / `interval_high` | 核定区间端点 | `ci_low`/`ci_high`, `lower_bound`/`upper_bound` |
| `effective_n` | 核定有效样本量 | `n_eff`, `n_effective`, `ess` |
| `citable` | 核定是否可引用 | `is_citable`, `referenceable`, `citation_eligible` |
| `reason_category` | 不可引用原因类别 | `reason`, `reason_code`, `non_citable_reason` |
| `special_case` | 专门结论类别 | `special_conclusion`, `boundary_case` |

若清单字段缺失，诊断仍可运行，但该字段不会被纳入“清单不一致”计数；
`check --require-ledger` 可用于强制要求清单存在。

### 1.3 配置

配置对象可直接给出下列字段，也可放在 `policy` 或 `config` 子对象中。命令行参数优先于
配置文件。

| 配置 | 默认 | 说明 |
|---|---:|---|
| `domain_min` / `domain_max` | `0` / `120` | 听阈定义域；可按数据改为 dB HL 等其他范围 |
| `confidence_level` | `0.95` | 均值区间置信水平，必须位于 `(0,1)` |
| `min_citable_effective_n` | `20` | 低于该有效样本量即不可引用 |
| `degenerate_absolute_tolerance` | `1e-12` | 退化区间绝对容差 |
| `degenerate_relative_tolerance` | `1e-9` | 退化区间相对容差 |
| `low_acceptance_rate_warning` | `1e-4` | 低接受效率提示阈值，不自动取消可引用性 |
| `clamp_interval_to_domain` | `true` | 是否将区间显式截到定义域 |
| `relative_tolerance` | `1e-6` | 中心量和区间端点清单比较容差 |
| `rate_relative_tolerance` | `1e-9` | 接受率清单比较容差 |

## 2. 命令

### 2.1 诊断

```bash
rsdiag diagnose \
  --batches batches.ndjson \
  --ledger ledger.jsonl \
  --config config.json \
  --out report.json
```

### 2.2 验收检查

```bash
rsdiag check \
  --batches batches.ndjson \
  --ledger ledger.jsonl \
  --config config.json \
  --out report.json \
  --require-ledger
```

没有提供清单时，`check` 只检查内部有限性及主题估计隔离约束，不判断清单一致性。
提供清单后，任一计数、接受率、中心量、区间端点、有效样本量、可引用裁决、原因类别
或专门结论超出容差都会使进程返回 `1`。

### 2.3 两轮结果比较

```bash
rsdiag compare --left base.json --right scaled.json --out comparison.json
```

用于检查：

- 同一批次的接受率、中心量、区间和可引用裁决是否一致；
- 被试分组中心量及整体中心量是否一致；
- 分组相对整体中心量的方向是否翻转。

重新切分后批次标识可能整体改变，此时逐批标识不能一一对应；比较报告会分别给出
`batch_level_consistent`、`aggregate_consistent` 和 `split_consistent`。
`aggregate_consistent` 只检验分组/整体结论，适用于“同一组接受样本被重新划分”的场景。

### 2.4 生成示例和自检

```bash
rsdiag synth --out-dir samples/demo --batches-count 60 \
  --requested 20000 --accepted-cap 500 --seed 7
rsdiag selftest
```

## 3. 统计定义

对每个批次：

- `accepted_count = accepted_sample_count = accepted_values.size()`。
- `acceptance_rate = accepted_count / requested_samples`；`requested_samples == 0`
  属于输入错误，不会把接受率静默记为零后继续处理，而是给出
  `invalid_requested_samples`。
- `effective_n = accepted_count`。拒绝采样产生的是等权目标样本，因此有效样本量就是
  实际接受样本数；请求次数只在接受率分母中出现。
- 中心量 `center` 是接受听阈样本的算术均值。
- 标准差使用样本标准差（分母 `n-1`）；`standard_error = s / sqrt(n)`。
- 区间为 Student-t 均值区间：

  ```text
  center +/- t((1 + confidence_level) / 2, n - 1) * standard_error
  ```

  `n = 1` 时给出显式点区间 `[value, value]`，但仍不可引用；`n = 0` 时中心量和
  区间均为 `null`。
- 默认将区间端点显式限制在定义域内，并通过
  `flags.interval_low_clamped` / `flags.interval_high_clamped` 标记是否发生截断。
- 批次内有限值范围 `range = max - min`。若

  ```text
  range <= absolute_tolerance + relative_tolerance * max(1, |min|, |max|)
  ```

  则标记为 `narrow_range`；常量值同时标记为 `constant_values`。二者统一产生
  `degenerate_values` 裁决。
- `proposal_scale` 和 `target_shape` 原值写入报告，但故意不参与接受率和形状摘要。
  因而二者按任意同一正系数联合缩放时，接受次数、接受率、中心量、区间与裁决均不变；
  提议尺度与目标宽度是否匹配也不会引入额外分支。

分组和整体主题估计不是“批次中心量的简单平均”，而是把所有可引用批次的接受样本
合并后重新计算均值与 Student-t 区间。这样在样本总量不变时，同一组样本重新切分为
不同批次不会改变分组或整体中心量；零接受批次仍保留为独立批次记录，不会被丢弃或
静默并入估计。

## 4. 可引用裁决

裁决按以下优先级取第一个命中的原因：

| 优先级 | `reason_category` | 条件 | 中心量/区间 | 参与主题估计 |
|---:|---|---|---|---|
| 1 | `invalid_requested_samples` | 请求次数为 0 | 可能给出，但不可用 | 否 |
| 2 | `invalid_value` | 接受值含非有限数 | 仅显式标记 | 否 |
| 3 | `invalid_domain` | 定义域非法或样本越界 | 可能给出，但不可用 | 否 |
| 4 | `zero_accept` | `accepted_count == 0` | 均为 `null` | 否 |
| 5 | `single_accept` | `accepted_count == 1` | 点区间 | 否 |
| 6 | `degenerate_values` | 常量或数值上极窄的取值 | 显式有限区间 | 否 |
| 7 | `insufficient_effective_samples` | `effective_n < min_citable_effective_n` | 完整区间 | 否 |
| - | 无原因 | 以上均不命中 | 完整区间 | 是 |

补充规则：

- `endpoint_low` / `endpoint_high` / `endpoint_any` 是边界标志，不单独取消可引用性。
- `low_acceptance_efficiency` 是效率提示，也不单独取消可引用性；只要接受样本量、
  取值范围和定义域合法，低接受率批次仍可参与主题估计。
- 不可引用批次的 `requires_resample` 为 `true`，并逐条进入 `resample_queue`；
  不按被试分组整组剔除。
- `special_case` 对零接受、单接受、退化值和端点边界分别给出稳定标签；
  `special_conclusion` 给出可读结论。
- `declared_count_mismatch` 只提示批次声明次数与实际数组长度不一致；实际值以
  `accepted_values` 为准。

## 5. 输出

顶层输出包含：

| 字段 | 含义 |
|---|---|
| `schema_version` | 当前为 `1.0` |
| `status` | 所有启用的检查通过时为 `ok`，否则为 `attention` |
| `policy` | 本次运行实际使用的统计与裁决参数 |
| `method` | 方法与隔离规则摘要 |
| `summary` | 批次数、各类不一致计数、外部清单检查状态 |
| `overall_estimate` | 仅可引用样本合并后的整体主题估计 |
| `groups` | 按被试分组给出的主题估计和方向 |
| `batches` | 逐批完整诊断、标志、清单值及比较结果 |
| `non_citable_batches` | 全部不可引用批次的最小定位记录 |
| `resample_queue` | 全部需重抽批次及原因 |

逐批关键字段：

- `accepted_count`、`accepted_sample_count`、`acceptance_rate`、`effective_n`；
- `center`、`interval_low`、`interval_high`、`standard_deviation`、
  `standard_error`、`critical_value`、`point_interval`；
- `citable`、`requires_resample`、`adjudication`、`disposition`；
- `reason_code`、`reason_category`、`reason_detail`、`special_case`、
  `special_conclusion`；
- `flags`：零接受、单接受、常量、窄区间、端点、越界、非有限、声明次数不一致、
  低接受效率和区间截断；
- `ledger` 和 `comparison`：核定原值以及逐字段误差。

相对误差统一按 `|computed - reference| / |reference|` 计算；参考值为零时退化为
绝对误差。这避免了对小于 1 的接受率使用过宽的绝对容差。

## 6. 规模与资源

输入读取、充分统计量累计和报告输出均为线性复杂度。批次处理占用与单批接受值数量
成正比，引擎持久保存的是每批均值/方差统计而不是全部样本。本地参考压力测试
（900 批、每批 200000 次请求、约 1.08 GiB 输入）结果为约 23.2 s、峰值常驻内存
约 11.5 MiB。建议使用 Release 构建：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

## 7. 退出码

| 退出码 | 含义 |
|---:|---|
| `0` | 成功；`check` 所有启用检查通过 |
| `1` | `check` 发现不一致、清单缺失（启用 `--require-ledger`）或非有限指标 |
| `2` | 文件、JSON、配置或运行时错误 |
| `64` | 命令行参数错误 |
