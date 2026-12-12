# gestureqc：手语动作片段会话级批量复核器

`gestureqc` 面向固定结构、固定权重的 21 关键点动作片段模型，提供可在单机多核 CPU 上复现的批量复核流水线。它按片段稳定身份输出八类动作、置信度和概率，按录制会话汇总类别分布，并单独交付整段无效、仅一个有效帧和半精度数值不稳三类人工复核清单。

组件只依赖 Python 3.10+ 与 NumPy；PyTorch 可选，仅用于读取 `.pt/.pth` 权重。运行不需要网络、GPU、数据库或外部账号。

## 快速开始

```bash
python -m gestureqc all --root . --seed 20261211 \
  --batch-size-min 8 --batch-size-max 64 --max-batch-frames 32768

python -m pytest -q
```

`all` 会生成固定模型、边界样例、逐片段全精度参考归档，以及含全精度/半精度/组批/长短隔离审计的报告。主要输出位于：

```text
model/model_config.json
model/weights.npz
data/sample/corpus.jsonl
data/sample/reference.jsonl
artifacts/sample/report.json
artifacts/sample/results.jsonl
artifacts/sample/results_fp16.jsonl
artifacts/sample/clip_to_session.json
artifacts/sample/session_summary.json
artifacts/sample/manual_review.json
artifacts/sample/summary.json
```

分步执行：

```bash
python -m gestureqc init-model --out model
python -m gestureqc generate --kind sample --out data/sample
python -m gestureqc reference \
  --corpus data/sample/corpus.jsonl \
  --config model/model_config.json \
  --out data/sample/reference.jsonl
python -m gestureqc verify \
  --corpus data/sample/corpus.jsonl \
  --config model/model_config.json \
  --reference data/sample/reference.jsonl \
  --out artifacts/sample \
  --batch-size-min 8 --batch-size-max 64
```

## 输入格式

### JSONL / JSON

一行或数组中的一项对应一个片段。下面只画出一帧里的两个关键点作结构示意，实际每帧必须是 21 个关键点：

```json
{
  "clip_id": "CLIP-0001",
  "session_id": "SESSION-03",
  "frames": [
    [[0.12, -0.31, 0.98], [0.08, -0.27, 0.96]],
    [[0.13, -0.30, 0.97], [0.09, -0.26, 0.95]]
  ],
  "valid_start": 12,
  "valid_end": 87
}
```

- 每帧必须包含 21 个关键点；默认格式为 `[x, y, visibility]`，也接受无可见度的 `[x, y]`、扁平 63 维数组和 `{x, y, visibility}` 对象。
- `valid_start` 与 `valid_end` 默认按闭区间解释；若导出文件使用半开区间，请使用 `valid_end_exclusive`。`auto` 模式会在 `valid_end == frame_count` 时自动识别为半开区间。
- 也接受 `valid_mask` / `frame_mask` / `frame_valid`。显式区间、帧掩码和关键点可见度会同时生效；区间外帧、无可见关键点的帧和零填充不会进入任何统计。
- 常见别名已兼容，例如 `fragment_id`、`recording_session`、`keypoints`、`valid_frame_start`、`valid_end_exclusive`。

### NPZ

大规模语料可直接使用 NPZ，避免逐帧文本解析：

```text
frames                  float  (total_frames, 21, 2/3/4)
offsets                 int    (clip_count + 1,)
clip_ids                str    (clip_count,)
session_ids             str    (clip_count,)
valid_start             int    (clip_count,)
valid_end or valid_end_exclusive
frame_valid             bool   (total_frames,)  可选
```

`generate --kind benchmark` 生成的正是这一格式。

## 判定与掩码口径

- 每个片段以 `clip_id + occurrence + source_index` 形成稳定记录键，批内位置、尾批位置和投送顺序都不构成身份。
- 有效帧数为 0 时输出 `status = undecidable`、`undecidable_reason = all_frames_invalid`，类别为空、置信度为 0，且不计入会话类别分布。
- 有效帧数为 1 时输出 `single_valid_frame`，同样不计入分布。
- 有效区间外的首尾帧在进入归一化、投影和池化前已经裁掉。仅首尾无效帧坐标不同、有效帧相同的两个片段，其类别和置信度逐位一致。
- 每片段归一化只使用自身有效且可见的关键点；池化使用有效帧上的掩码均值与标准差；批内不引入补齐位置，也没有跨片段统计。
- 相同有效帧内容通过确定性内容摘要复用同一推断结果，保证重复标识、重复片段和边界对不会因 BLAS 行位置产生末位差异。

## 固定模型与两种精度路径

`model/model_config.json` 与 `model/weights.npz` 记录并校验模型的 SHA-256 与数组内容摘要。默认模型结构为：

```text
21 keypoints x (x, y, visibility)
  -> per-clip visible-keypoint normalisation
  -> fixed frame projection + tanh
  -> masked mean/std pooling over effective frames
  -> fixed linear softmax head
  -> 8 action classes
```

- 全精度路径：FP64 特征、权重与累加。
- 半精度路径：权重与池化激活固定量化为 FP16，矩阵运算以 FP32 累加；推理结果与全精度归档独立比较。
- `verify` 的吞吐对照使用两档共同批大小 `min(32, batch_size_max)`，并按交替顺序重复 3 次、取各自最短墙钟；类别、置信度和组批结论来自完整结果，不受计时重复影响。

## 输出语义

`results.jsonl` 每个输入片段恰有一条结果，字段包括稳定记录键、片段标识、会话、重复序号、源顺序、有效帧数、原帧数、状态、类别、置信度和八类概率。

`clip_to_session.json`：

- 同一 `clip_id` 多次出现在同一会话时，保留出现次数与每次源顺序。
- 同一 `clip_id` 跨会话出现时，`session_id` 为 `null`，同时列出 `session_ids`、`conflict = true`，并写入 `conflicts` 清单，不静默指派会话。

`session_summary.json` 每会话包含总出现数、唯一片段数、有效片段数、不可判片段数、各类别计数、主导类别、主导比例和建议动作。跨会话重复标识不会被静默指派；这些标识在各自实际出现会话的统计中仍按出现次数计数，并通过 `conflicting_occurrence_count` 与 `conflicting_clip_ids` 显式标出，供人工审计。

- `annotate_valid_frames` / 补注有效帧：存在不可判片段；
- `adopt` / 直接采用：主导类别比例达到配置阈值；
- `rerecord` / 退回重录：类别分布不足。

`manual_review.json` 将复核原因分为互斥三类：

```text
all_invalid          整段无效或有效区间为空
single_valid_frame   仅一个有效帧
fp16_unstable        半精度类别变化或置信度偏差超过阈值
```

`fp16_unstable` 条目同时给出 `full_class`、`fp16_class`、`class_difference` 和 `confidence_delta`。`total` 始终等于三类计数之和。

## 资源档基准

生成并验证 1500 片段档：

```bash
python -m gestureqc generate --kind benchmark \
  --out artifacts/bench_1500/corpus.npz --records 1500 --average-length 120
python -m gestureqc benchmark \
  --corpus artifacts/bench_1500/corpus.npz \
  --config model/model_config.json \
  --out artifacts/bench_1500/final \
  --records 1500 --average-length 120 \
  --batch-size-min 8 --batch-size-max 64
```

生成并验证 6000 片段、平均 120 帧、长短相差 30 倍的混排档：

```bash
python -m gestureqc generate --kind benchmark \
  --out artifacts/bench_6000_mixed/corpus.npz \
  --records 6000 --average-length 120 --mixed
python -m gestureqc benchmark \
  --corpus artifacts/bench_6000_mixed/corpus.npz \
  --config model/model_config.json \
  --out artifacts/bench_6000_mixed/final \
  --records 6000 --average-length 120 --mixed \
  --batch-size-min 8 --batch-size-max 64
```

最终实测：

| 语料 | 全精度耗时 | 半精度耗时 | 加速 | 峰值 RSS | 归档一致率 | 半精度类别差 | 最大置信度差 | 组批最大置信度差 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1500 × 平均 120 | 2.006 s | 1.429 s | 28.7% | 145.7 MiB | 100% | 0 | 3.17e-4 | 3.61e-5 |
| 6000 × 平均 120 / 30× 长短混排 | 8.628 s | 4.871 s | 43.5% | 434.7 MiB | 100% | 0 | 3.56e-4 | 5.73e-5 |

6000 混排档的最短片段单独成批与同 1200 帧长片段同批相比：FP64 置信度差 `2.22e-16`，FP16 置信度差为 0，类别完全一致。两档均落在题目允许的资源组合内。

## 测试

```bash
python -m pytest -q
```

测试覆盖固定权重校验、全精度归档对齐、半精度上限、重复标识与跨会话冲突、整段无效/单帧不可判、首尾无效帧裁剪不变量、批大小 8/64 与乱序不变性、会话计数闭合、基于全精度归档的半精度复核清单、三类计数闭合，以及 CLI 一键端到端运行。
