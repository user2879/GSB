# bindingqc：古籍装帧多任务缺陷批量判别流水线

`bindingqc` 是一条本地、确定性、仅前向的多任务（多标签）批量推断流水线。它把每叶装帧记录的形变观测序列按批送入固定结构、固定权重的判别模型，输出按 `record_id` 稳定归属的逐叶多类别判定、逐类概率、无缺陷清单、弃权清单与按工序批次的分组统计。

组件只依赖 Python 3.10+ 与 NumPy，不需要网络、GPU、数据库或外部账号（本机未安装 PyTorch，全部计算用 NumPy 完成）。默认把 BLAS/OMP 数值线程限制为 1，以稳定控制峰值常驻内存；显式设置同名环境变量可覆盖该默认值。

## 快速开始

```bash
python -m bindingqc all --root . --batch-size 32
python -m pytest -q
```

`all` 会生成固定权重模型、覆盖边界条件的样例语料、逐条单样本（无补齐）参考结果、整批归档与批量报告。也可分步执行：

```bash
python -m bindingqc init-model --out model
python -m bindingqc generate --kind sample --out data/sample
python -m bindingqc reference \
  --corpus data/sample/corpus.jsonl \
  --config model/model_config.json \
  --out data/sample/reference.jsonl
python -m bindingqc run \
  --corpus data/sample/corpus.jsonl \
  --config model/model_config.json \
  --reference data/sample/reference.jsonl \
  --out artifacts/sample_report.json \
  --batch-size 32
```

两档资源基准（4000 叶，独立子进程计量纯推断耗时与峰值 RSS）：

```bash
python -m bindingqc benchmark --out artifacts/bench_short \
  --leaves 4000 --average-length 256 --batch-size 32
python -m bindingqc benchmark --out artifacts/bench_mixed \
  --leaves 4000 --average-length 256 --batch-size 32 --mixed
```

## 固定多任务模型

`model/model_config.json` 与 `model/weights.npz` 固定结构与权重，类别数 10（允许区间 8–14）。模型只做前向计算：

1. 仅在每叶自己的有效步上做均值/标准差与标准化，缺测与批内补齐不参与任何统计。
2. 形变序列投影到一组固定的**正交缺陷通道**；对有效位置做掩码匹配滤波，得到各类别相互独立的通道分数。掩码下先在有效子空间重新正交化，保证缺测位置不引入通道串扰。
3. 通道分数与掩码池化描述符进入固定线性头，每个缺陷类别是一个**独立 sigmoid**（多标签）：同一叶可同时成立多个类别，也可一个都不成立。
4. 类别概率 `>= defect_threshold(0.5)` 即该类缺陷成立；没有任何类别成立时，若最大概率 `< abstain_threshold(0.35)` 判为弃权，否则判为无缺陷。
5. 有效步少于 2（0 步、1 步、整段缺测）时不做任何“猜一个类别”的替代，统一判为弃权、概率为空、不计入任何类别。

权重文件受 SHA-256 与数组内容摘要双重校验，加载后数组只读，推断过程不更新参数。

## 判定、弃权与计数口径

- 逐叶给出 `triggered_class_indices` / `triggered_classes` 多类别结论与逐类概率，可逐类比对，不合并成单一结论。
- 无缺陷叶进入 `no_defect_list`，弃权叶进入 `abstain_list`，两者分列且都不计入任何类别成立叶数。
- 同一 `record_id` 的重复行在计数前合并为唯一一条结果，重复造成的计数增量为 0；重复行若声明了不同工序批次，会进入 `batch_assignment_conflicts` 审计而不会被静默改派。
- 逐类成立叶数按“每个成立类别各计一次”汇总，多标签叶在每个命中类别中各计一次。
- 每条唯一叶按其 `batch_id` 归入工序批次，批次统计含命中缺陷类别、无缺陷叶数、弃权叶数与平均最大概率。

## 权重整体缩放不变量

`scale-check` 把模型全部权重数组同乘 0.5、1、2、4 后重跑：由于每类是固定阈值的独立 sigmoid，且语料目标 logits 都构造在缩放安全区内（激活类在 0.5x 后仍为正、非激活类在 4x 后仍为负、弃权类始终低于弃权阈），逐叶判定、逐类计数、无缺陷与弃权计数在每个因子上均与未缩放口径完全一致。

样本权重（`sample_weight`）只参与梯度目标的全局归一化（归一到和为 1），不影响逐叶前向结果；因此样本权重整体缩放既不改变任何判定，也不改变梯度范数。

## 梯度范数

目标取模型自身的阈值化判定（固定权重的确定性函数），对加权平均多任务 BCE 求梯度并取各权重数组 Frobenius 范数。样本权重全局归一化使范数对样本权重整体缩放不变；目标与批次构成无关，批规模 8/32/64 下范数相对差为 0（远小于 1e-3）。

## 长序列与内存

批处理按“叶数上限 + 补齐位置 token 预算（65536）”双约束分桶，批内按长度降序减少补齐；20000 步序列不会与短序列拼成巨型张量。所有补齐位/缺测位在投影、池化、通道打分与置信度计算前已被掩码排除，因此批大小、长短混排与投送顺序都不改变单叶结果。正交基按长度缓存，混排（含 0/1/数十/上万/20000 步）推断耗时与同规模全短序列之比约 1.1x。

## 命令摘要

| 命令 | 作用 |
| --- | --- |
| `init-model` | 生成固定结构与固定权重 |
| `generate` | 生成边界样例或 4000 叶基准/混排语料 |
| `reference` | 逐条、无补齐生成归档参考 |
| `archive` | 整批一次执行的归档统计与梯度范数 |
| `run` | 流式多任务批推断、对齐参考并输出报告 |
| `compare` | 报告与归档/参考逐叶对照 |
| `scale-check` | 权重 0.5x–4x 缩放不变量核对 |
| `gradient` | 批规模 8/32/64 梯度范数与样本权重不变量 |
| `verify` | 复核已有报告 |
| `benchmark` | 独立子进程跑完整资源档并写摘要 |
| `all` | 一键生成模型、样例、参考、归档与报告 |

## 目录

```text
bindingqc/
  schema.py     语料解析、稳定身份、重复合并与冲突审计
  model.py      固定权重加载、正交通道多任务前向、批/单条路径、梯度
  generate.py   确定性边界样例与资源档语料
  pipeline.py   流式批处理、计数、三类清单、批次分组、参考对照、梯度范数
  cli.py        命令行入口
model/          固定模型配置与权重
data/sample/    边界样例语料与逐条参考
tests/          验收测试
artifacts/      样例报告/归档与两档基准摘要
```
