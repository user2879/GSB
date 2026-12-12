# 浮游生物光谱窗口分批判别工程

工作区原始内容只有需求说明（`README.md`），不含语料或模型。本工程补齐了
确定性的固定模型、固定语料（含复核参考清单）、掩码感知分批推断管线，以及对
需求 1–8 逐项核对的验收脚本。全部仅依赖 Python 3 标准库与 NumPy，纯 CPU。

## 目录

- `spectral/frozen_model.py`：结构与权重固定的判别模型，固定种子生成并落盘，
  所有运行加载同一份 `data/frozen_model.npz`。
- `spectral/features.py`：掩码感知特征与推断核心。所有统计量只在有效采样点上
  计算，无效点不以零值混入；推断逐窗口用纯元素级 NumPy 运算完成，不触发随批
  形状变化的 BLAS 内核，因此单条与任意批位置的浮点结果逐位一致。
- `spectral/corpus.py`：固定种子的语料生成与流式读取。覆盖整段无有效采样
  （EMPTY）、仅一个有效点（SINGLE）、乱序到达、同 `(station_id, seq)` 重复
  回传（字节级相同载荷）；波段数在 48–4096 间变化。光谱与掩码存于扁平二进制
  文件加偏移表，读取时每次只物化一个批次。
- `spectral/pipeline.py`：端到端分批推断、异常隔离、去重、站级台账与吞吐/
  峰值常驻内存计量。
- `bin/build_assets.py`：生成模型与两套语料（3000 窗/8 站、12000 窗/24 站）。
- `bin/build_reference.py`：以单窗口口径生成复核组参考清单。
- `bin/run_batch.py`：单次分批推断入口。
- `bin/verify.py`：验收脚本，质量项在进程内核对，吞吐与峰值 RSS 用独立子进程
  分别测量。

## 复现步骤

```bash
python3 bin/build_assets.py      # 固定模型 + 两套语料（确定性）
python3 bin/build_reference.py   # 单窗口口径参考清单
python3 bin/verify.py            # 需求 1–8 全量验收
```

单独运行某批规模：

```bash
python3 bin/run_batch.py --profile-dir data/large \
    --model data/frozen_model.npz --batch-size 64 --out-dir output/large/bs64
```

## 关键设计如何对应缺陷

- 批内类别整体偏移：旧做法把填充零当作真实采样参与均值/方差。这里每个统计量
  都带逐点掩码，填充位永不参与，高无效比例窗与极少有效点窗走同一条界限。
- 跨位置结果漂移：逐窗口、无 BLAS 的固定归约顺序 + 固定宽度填充，使窗口结果
  只取决于自身字节与固定权重，与批首/批中/尾批无关（验收中 `position_diff=0`、
  置信度最大偏差 `0.0`）。
- 异常窗混入计数：EMPTY/SINGLE 在逐窗口明细中保留显式 `status`、站标识与模型
  结论，但不进入任何站的有效计数与类别分布。
- 重复回传计两遍：语料显式标注 `is_duplicate`，台账只收录原件；重复件仍给出
  与原件逐位相同的类别与置信度，但 `unique_in_ledger=0`。
- 内存：语料流式读取、每批固定宽度临时数组，12000 窗/4096 波段下峰值常驻约
  81–157 MiB，远低于两组上限。

## 输出

- `output/<profile>/bs<N>/window_results.csv`：逐窗口类别、置信度、站归属、
  站内序号、异常状态与台账唯一性。
- `output/<profile>/bs<N>/station_summary.csv`：逐站有效计数、异常计数、重复
  记录数与类别分布（各类计数之和等于该站有效窗口数）。
- `output/<profile>/bs<N>/run_report.json`：端到端墙钟吞吐与进程峰值 RSS。
- `output/verification_report.json`：全部质量与性能核对结果。
