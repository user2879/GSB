# 港口系泊张力嵌入批处理交付说明

## 背景与补齐内容

工作区原始内容只有需求说明 `README.md`，没有题面所述的批窗口文件、固定模型或
监测站参考清单。为使交付可复现，本工程补齐了：

- 确定性的固定嵌入判别模型 `data/frozen_model.npz`；
- 两套固定资产业务批次：`data/quality`（每批 16–256 窗，覆盖异常、重传、
  薄证据与超 800 窗缆位）和 `data/large`（4000 窗、单窗 16–512 步）；
- 监测站口径的单窗口独立参考清单，位于各 profile 的 `reference/`；
- 分批归约内核、命令行入口和逐项验收脚本。

全部代码只依赖 Python 3、NumPy 与标准库，无 GPU 或编译依赖。

## 复现

```bash
python3 bin/build_assets.py      # 固定模型 + quality/large 批次（确定性）
python3 bin/build_reference.py   # 单窗口、一次合并口径的参考清单
python3 bin/verify.py            # 需求 1–8，吞吐/RSS 用独立子进程测量
```

单次运行：

```bash
python3 bin/run_batch.py \
  --profile-dir data/quality \
  --model data/frozen_model.npz \
  --out-dir output/quality
```

可选 `--chunk-windows N` 控制内部处理块。内部块只限制临时数组内存，不改变
窗口归属、去重或贡献合并顺序；已核对 `N=17` 与默认值的逐索引结果差异仅约
`1.6e-15`。

## 输入契约

Profile 目录中有 `manifest.json`，`batches` 按真实到达顺序排列。每个批次是
一个未压缩 NPZ，字段如下：

| 字段 | 形状 | 含义 |
| --- | --- | --- |
| `cable_ids` | `[N] int64` | 缆位号；`-1` 表示缺失 |
| `window_ids` | `[N] int64` | 跨批次稳定窗口身份 |
| `record_ids` | `[N] int64` | 本批到达记录号 |
| `labels` | `[N] int64` | 监督状态标签 |
| `offsets` | `[N+1] int64` | 扁平观测点切分；相等表示零长窗口 |
| `embedding_indices` | `[P] int32` | 每个观测点映射到的共享嵌入索引 |
| `tensions` | `[P] float64` | 张力观测值 |
| `mask` | `[P] bool` | 有效观测掩码 |

`P = offsets[-1]`。窗口的接收顺序为 manifest 顺序，批内为记录顺序，不按缆位号
重排。

## 内核口径

固定模型为 `E[V,D]`、`W[D,S]`、`b[S]`（本交付 `V=521,D=4,S=4`）。对窗口
`w` 的有效观测点集合 `M_w`，定义

```text
pooled_w = mean_{i in M_w}( E[idx_i] * tanh(tension_i) )
logits_w = pooled_w W + b
diff_w   = softmax(logits_w) - onehot(label_w)
```

每个有效点对共享嵌入表的贡献系数为
`tanh(tension_i) / |M_w| * diff_w`。同一 `(cable, embedding_index)` 的所有点系数
先按状态分量相加，再统一右乘 `W`，得到该缆位该索引的合并梯度贡献。因此结果只
取决于有效点集合与首次归属，不取决于批次切分、块大小或 arrival/缆位排序。

窗口按 `window_ids` 做全局首次归属。后到副本的 `dedup_disposition` 为
`DUPLICATE`，贡献与命中为 0，但其状态和置信度直接继承首次原件，防止重传造成
重复计数或方向漂移。

## 异常与可用性

- `EMPTY_MASK`：窗口长度大于 0，但有效掩码全 false；
- `SINGLE_SAMPLE`：恰好一个有效采样；
- `REJECTED`：零长度、张力含非有限值、缆位号缺失，以及索引越界/标签非法等
  防御性条件。拒绝条目保留批次号、记录号和可用的缆位号，不影响同批其它窗口；
- 两类显式异常窗口都不进入任何命中计数或贡献合并。

全局可用性规则固定为：首次归属的有效窗口数至少 8、有效观测点至少 8、且至少
涉及 2 个嵌入索引。不可用条目给出 `INSUFFICIENT_VALID_WINDOWS`、
`INSUFFICIENT_VALID_OBSERVATIONS`、`INSUFFICIENT_INDEX_DIVERSITY` 的组合原因。
该规则同时作用于少于 8 窗与超过 800 窗的缆位，不会因窗口规模改变阈值。

## 输出

每个批次目录 `output/<profile>/batches/<batch_id>/` 包含：

- `index_summary.csv`：逐嵌入索引命中数、各维合并贡献和 L1/L2；
- `cable_summary.csv`：逐缆位窗口/有效窗口/命中/有效观测点/异常/重复计数；
  `index_contributions` 字段以 `索引:g0,g1,g2,g3|...` 列出该缆位涉及的每个索引
  及其合并贡献；`embedding_indices` 同时给出索引集合；
- `availability.csv`：逐缆位可用性、证据计数、唯一索引数和原因类别。

Profile 根目录另含全局版本，以及：

- `window_results.csv`：逐窗口状态、置信度、异常结论、首次归属和计入状态；
- `duplicate_ledger.csv`：覆盖所有重复身份的全部到达记录，首件标记
  `FIRST_OWNER_*`，后件标记 `DUPLICATE_SUPPRESSED`；
- `rejections.csv`：逐条拒绝窗口及批次、原因类别；
- `batch_cable_sets.csv`：每个批次实际出现的缆位集合；
- `run_report.json`：整批墙钟吞吐、进程峰值 RSS、分阶段耗时与计数摘要。

## 自测结果

`python3 bin/verify.py` 当前结果：

- quality：521 个有效命中索引，逐索引最大相对偏差 `1.3e-15`，坏索引 0；
  18 个缆位计数与逐索引贡献均与参考清单一致；17 条显式异常结论；
- large：521 个有效命中索引，逐索引最大相对偏差 `2.8e-15`，坏索引 0；
  20 个缆位一致，9948 个逐缆位逐索引贡献条目一致；
- 重复清单、拒绝清单、批次缆位覆盖、可用性判定均为零缺失/零矛盾；
- 性能组合 B 成立：4000 窗口完整批次的中位吞吐约 `5073 win/s`，峰值 RSS
  约 `62.2 MiB`，对应门槛为 `>=4500 win/s` 且 `<=140 MiB`。

性能与质量验证使用不同的计数路径：参考清单逐窗口独立核算，内核按批向量化归约；
吞吐和 RSS 在全新单进程中测量，避免验收脚本自身内存污染结果。
