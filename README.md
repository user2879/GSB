# vibstate：设备振动周期批量状态判别器

`vibstate` 是一条本地、确定性、仅前向的批量推断流水线。它把每台设备一个巡检时段的振动周期序列按批送入固定结构、固定权重的状态判别模型，输出按 `(device_id, inspection_period)` 稳定归属的状态、置信度、池化值及待跟进清单。

组件只依赖 Python 3.10+ 与 NumPy，不需要网络、GPU、数据库或外部账号。默认把 BLAS/OMP 数值线程限制为 1，以稳定控制峰值常驻内存；显式设置同名环境变量可覆盖该默认值。

## 快速开始

```bash
python -m vibstate all --root . --batch-size 32
python -m pytest -q
```

`all` 会生成固定权重模型、覆盖边界条件的样例语料、逐条单样本参考结果和批量推断报告。也可分步执行：

```bash
python -m vibstate init-model --out model
python -m vibstate generate --kind sample --out data/sample
python -m vibstate reference \
  --corpus data/sample/corpus.jsonl \
  --config model/model_config.json \
  --out data/sample/reference.jsonl
python -m vibstate run \
  --corpus data/sample/corpus.jsonl \
  --config model/model_config.json \
  --reference data/sample/reference.jsonl \
  --out artifacts/sample_report.json \
  --batch-size 32
```

两档完整资源验证：

```bash
python -m vibstate benchmark --out artifacts/bench_512 \
  --devices 4000 --average-length 512 --batch-size 32

python -m vibstate benchmark --out artifacts/bench_2048 \
  --devices 4000 --average-length 2048 --batch-size 32
```

`benchmark` 在独立子进程中执行纯推断并记录该进程的耗时与 `ru_maxrss`，因此生成语料、生成参考结果和比较清单不会被误算进推理资源指标。

## 输入语料

语料为 UTF-8 JSONL，一行对应一条设备巡检记录。规范字段如下：

```json
{
  "device_id": "DEV-000017",
  "inspection_period": "2026-12-11T00:00/2026-12-11T04:00",
  "values": [1.23, 1.19, null, 1.25],
  "mask": [true, true, false, true]
}
```

- `device_id`：设备编号，按原字符串保存，不做前缀拆分。
- `inspection_period`：巡检时段标识，与设备编号共同构成默认稳定身份。
- `values`：按物理周期位置排列的一维振动值。缺测位置可为 `null` 或数值，但必须与 `mask` 对齐。
- `mask`：一维布尔或 0/1 数组。`false` 为缺测；没有 `mask` 时以 `values` 中有限值推断有效位。
- `record_id`：可选。若同一 `(device_id, inspection_period)` 确实存在多条独立记录，必须提供唯一 `record_id`，防止静默合并。
- `missing_spans` / `missing_indices`：可选，分别用半开区间 `[start, end)` 或下标进一步声明缺测；它们只会把位置标为无效，不能把无效位置重新标为有效。
- `values_path` / `mask_path`：可选，相对于语料文件目录的 `.npy` 或单数组 `.npz` 路径。

解析器也接受常见别名（例如 `sequence`、`valid_mask`、`period_id`），方便接入已有导出文件。重复且无法区分的稳定身份会直接报错，不会把两条设备记录合并。

## 固定模型

`model/model_config.json` 与 `model/weights.npz` 固定结构和权重。模型只做前向计算：

1. 仅在每台设备自己的有效周期上计算均值、标准差与相邻周期差分；缺测和批内补齐不参与任何归一化统计。
2. 每个有效位置形成 6 维特征，经固定投影与 `tanh` 得到隐表示。
3. 对有效位置做掩码均值池化，与有效周期上的均值/标准差一起进入固定线性分类头。
4. 稳定 softmax 得到状态概率与置信度。
5. 有效周期少于 2 个时不执行任何“猜一个类别”的替代，统一输出 `state = "undecidable"`、`status = "undecidable"`、`confidence = 0.0`。

权重文件同时受 SHA-256 和数组内容摘要校验。加载后数组只读，推理过程不更新参数。

## 掩码与池化口径

批处理会把变长序列补齐到批内最大长度，但补齐值在以下所有环节之前已被掩码排除：

- 逐设备均值、方差和标准化；
- 相邻周期差分与特征投影；
- 隐表示池化；
- 置信度与状态统计。

因此批大小、同批长短混排和投送顺序不会改变单台设备的结果。报告中的关键审计项包括：

- `effective_position_coverage = 1.0`：全部有效位置都参与池化；
- `non_effective_positions_counted = 0`：缺测位与补齐位计入统计的数量为 0；
- `devices_dropped = 0`、`truncated_positions = 0`、`substituted_positions = 0`：不丢设备、不截长序列、不用邻设备值补位；
- `padding_positions_excluded` / `missing_positions_excluded`：被排除的补齐位和缺测位数量；
- `invalid_positions_counted_by_device = []`：若存在违规，逐设备列出；
- `undecidable_devices`：整段缺测和仅一个有效周期的设备明细。

## 输出

`run` 生成完整 JSON 报告，主要字段：

- `results`：逐设备结果，含 `device_id`、`inspection_period`、`record_key`、`state`/`status`、`confidence`、`pooled_value`、`valid_cycles`、`ignored_invalid_positions`、`decision` 等；
- `follow_up`：`direct`、`review`、`undecidable` 三类计数及总和校验；
- `follow_up_list`：每台设备的编号、巡检时段、状态、置信度与处理分类；
- `undecidable_devices`：不可判设备明细，供分析员安排补采；
- `invalid_positions_counted_by_device`：计入统计的非有效位置所属设备明细，正常应为空；
- `mask_audit`：有效位置覆盖率、补位/缺测排除量与丢弃/截断/补位审计；
- `comparison`：相对逐条单样本参考口径的状态不一致数/占比、最大置信度差、最大池化值差和身份错配数；
- `resource`：纯推断耗时、进程峰值 RSS 及允许资源组合判定；
- `model`：模型结构、权重摘要和只前向标记。

设备结果按 `(device_id, inspection_period, record_id, record_key)` 的稳定顺序输出。相同语料在不同批规模或投送顺序下，按稳定键比较的逐设备结果一致。

## 命令摘要

| 命令 | 作用 |
| --- | --- |
| `python -m vibstate init-model` | 生成固定结构与固定权重 |
| `python -m vibstate generate` | 生成边界样例或 4000 台基准语料 |
| `python -m vibstate reference` | 逐条、无补齐地生成旧口径参考 |
| `python -m vibstate run` | 流式批推断、对齐参考并输出报告 |
| `python -m vibstate compare` | 将已有报告逐设备对照参考 |
| `python -m vibstate verify` | 复核报告的资源、掩码、归属和数值界限 |
| `python -m vibstate benchmark` | 在独立进程跑完整资源档并写摘要 |
| `python -m vibstate all` | 一键生成样例、参考、批量报告 |

## 目录

```text
vibstate/
  schema.py        语料解析、稳定身份、重复身份拒绝
  model.py         固定权重加载、批量/单样本前向、不可判规则
  pipeline.py      流式批处理、参考比较、掩码审计、待跟进清单
  generate.py      确定性边界样例与资源档语料
  cli.py           命令行入口
model/             固定模型配置与权重
data/sample/       边界样例语料与逐条参考结果
tests/             验收测试
artifacts/         样例报告、两档基准摘要与报告
```

## 实测结果

当前实现的两档结果如下，完整数据见 `artifacts/bench_512/summary_512.json`、`artifacts/bench_2048/summary_2048.json` 和 `VERIFICATION.md`：

| 负载 | 纯推断耗时 | 峰值 RSS | 状态不一致 | 最大置信度差 | 最大池化差 | 有效覆盖率 | 非有效位计入 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 4000 台 / 平均 512 / 批 32 | 3.46 s | 59.3 MiB | 0 | 3.4e-16 | 3.4e-16 | 100% | 0 |
| 4000 台 / 平均 2048 / 批 32 | 14.20 s | 130.6 MiB | 0 | 7.8e-16 | 8.9e-16 | 100% | 0 |

两档均落在“耗时低位、内存低位”的允许组合内，且判定、置信度、池化、掩码与归属界限同时成立。
