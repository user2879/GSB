# rootembed：根系观测嵌入的追加式续训组件

`rootembed` 把一个本地 JSONL 批次中的植株生长序列与根系文字描述，续训到已有固定词表的
嵌入状态中。实现默认只依赖 Python 3.10+ 与 NumPy；`.pt`/`.pth` 归档在环境中存在 PyTorch
时才按需导入。旧词行冻结、新词行逐词归属、重复提交只认首条，整批以原子方式提交。

## 快速开始

```bash
# 生成包含空描述、新词-only、重复提交、缺失序列和 512 点边界的样例
python -m rootembed generate sample --out .

# 一比一跑一次扩充，并跑两次扩充后对照
python -m rootembed parity \
  --sample-root data/sample \
  --out artifacts/parity_sample

# 独立复核旧词行、逐样本结论、词频归属和两阶段一致性
python -m rootembed verify \
  --state artifacts/parity_sample/one_shot.npz \
  --old-embeddings model/old_embeddings.npz \
  --report artifacts/parity_sample/one_shot.report.json \
  --state-b artifacts/parity_sample/stage_b.npz

# 自动化测试
python -m pytest -q
```

一键验收：

```bash
python verify.py                 # 样例 + parity + pytest
python verify.py --full-scale    # 再跑 12000 条 x 512 点资源测量
python verify.py --scale-parity  # 3000 条 x 512 点，500 + 500 新词两阶段对照
# 或
RUN_FULL_BENCH=1 ./run_demo.sh
```

## 单批续训

```bash
python -m rootembed run \
  --corpus data/sample/corpus_all.jsonl \
  --config model/model_config.json \
  --old-embeddings model/old_embeddings.npz \
  --old-vocab model/vocab_old.json \
  --vocab data/sample/vocab_final.json \
  --word-counts data/sample/word_counts.json \
  --out artifacts/state.npz \
  --report artifacts/report.json
```

继续下一批时增加 `--state-in artifacts/state.npz`。`--vocab` 既可以是完整最终词表，也可以
只列本批新增词条；`--vocab-mode auto` 会自动判断。详细字段、别名和状态数组见
[`SPEC.md`](SPEC.md)。

旧词表内嵌在 `--old-embeddings` 中时不必再给 `--old-vocab`；若归档是裸 `.npy`/文本矩阵，
则用 `--old-vocab old_vocab.json` 单独提供旧词顺序，`--vocab` 只放本批新增词即可。

## 处理口径

- **旧词位置与取值**：旧词严格占前 `old_vocab_size` 行；输出旧行来自归档快照，不参与任何
  样本更新。空描述、新词-only 描述和缺失序列样本都无法改动旧行。
- **新词归属**：每个新词行只累计描述中确实含该词的首提交样本状态向量。重复提交在进入
  序列编码、词频和新词统计之前就被归并到 `(plant_id, observation_batch)` 的首次提交。
- **缺失观测**：首次提交但整段观测缺失的样本记为 `MISSING_SEQUENCE`；其描述非空时仍按
  文本参与词频，报告中的 `description_in_word_frequency` 明确区分两种情形。
- **分次扩充一致性**：状态保存首提交历史与逐词充分统计量；每次扩充都用最终词表重放同一
  批这些历史。故“两次追加词表”与“一次追加到同一最终词表”得到相同词条映射与嵌入行。
- **事务拒绝**：原始样本超过 12000 或本批新增词超过 2000 时返回 `E_BATCH_TOO_LARGE`
  （退出码 3），不写出任何新状态，已有状态保持可用。

## 输出

`--out state.npz` 包含最终 `vocab`、`embeddings`、旧行快照、逐词出现/含词样本计数、逐词
状态向量和首提交历史。`--out` 旁会写：

- `state.report.json`：全部逐样本结论、业务汇总、逐词更新计数、旧行与词频审计；
- `state.manifest.json`：状态摘要、词表规模、配置指纹和状态文件 SHA-256。

`report.json` 的 `summary` 直接给出本批进入训练的样本数、被归并数、整段观测缺失数、本次
新增词数和最终词表总条数，并校验三类样本计数之和等于全部原始样本数。

## 满规模实测

本机（Linux，Python 3.11，NumPy 1.26，无 GPU）实测：

| 负载 | 墙钟 | 峰值 RSS | 允许组合 |
| --- | ---: | ---: | --- |
| 12000 条 × 512 点，3000 旧词 + 2000 新词，`D=64` | **9.69 s** | **122.5 MiB** | RSS ≤ 384 MiB 且耗时 ≤ 150 s |

同一批次还通过了旧行最大偏差 0、非有限旧行 0、逐词计数 5000/5000 匹配、逐样本结论
12000/12000 覆盖以及独立 `verify`。完整结果见 `artifacts/bench_full/summary.json` 与
`artifacts/bench_full/report.json`。

另有一档 3000 条 × 512 点、1000 旧词、两批各追加 500 个新词的两阶段对照；其中 stage-A
描述里刻意混入了尚未入表的 stage-B 新词。一次扩充与两次扩充的最终 embedding 最大绝对
偏差为 **0.0**，词条映射差异为 **0**，旧词行归档偏差为 **0**，结果见
`artifacts/parity_scale/parity.json`（可用 `python -m rootembed generate parity ...` 重建）。

## 目录

```text
rootembed/
  schema.py       JSONL/别名/序列/掩码解析与稳定身份
  tokenizer.py    空白、Unicode、正则、最长词匹配分词
  model.py        固定配置、确定性序列编码器、新词行闭式更新
  engine.py       流式去重、历史快照、逐词归属、事务提交与报告
  io.py           NPZ/PT/NPY/JSON 读写、原子替换、词表与计数文件
  verify.py       归档、逐样本结论、汇总和两阶段一致性复核
  generate.py     边界样例与满规模基准生成
  benchmark.py    独立子进程测量墙钟与峰值 RSS
  cli.py          命令行入口
tests/            14 项验收测试
model/            固定配置与归档旧词样例
data/sample/      边界语料、两次扩充词表和逐词计数
artifacts/        样例 parity、满规模资源摘要与报告
```

## 原始业务要求

农业建模研究组把田间根系观测记录整理成文本片段入库：每条样本带植株编号、观测批次、
观测频率标记、一段不超过 512 个观测点的生长序列数值片段，以及对该植株根系的文字化
观测描述。语料规模随季节从 3000 条涨到 12000 条，词表则随田间新记录在线追加新词条，
研究员按批在本地节点上对植株状态嵌入做一次续训，把结果并入在线词表继续供下游状态
判别使用。

要求组件在 12000 条 × 512 点满规模下满足“RSS ≤ 384 MiB 且耗时 ≤ 150 s”或“耗时 ≤ 90 s
且 RSS ≤ 640 MiB”之一，并在任何情况下保持旧行位置/取值不变、新词贡献精确归属、重复
样本只计一次、空描述与缺失观测不污染旧词，以及分两次扩充与一次扩充的最终状态一致。
