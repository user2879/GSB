# 验收记录

环境：Linux/WSL Ubuntu，Python 3.11，NumPy，CPU 前向，无 GPU。

## 自动化测试

```text
$ python -m pytest -q
...........                                                              [100%]
11 passed
```

覆盖固定权重摘要与只读性、模型加载、有效区间与别名解析、重复标识、跨会话冲突、边界裁剪不变量、全精度归档比较、半精度门限、批大小/乱序不变性、会话计数闭合、三类复核清单和 CLI 端到端运行。

## 样例

`python -m gestureqc all --root .` 生成 59 条边界样例：

- 全精度与单片段归档一致：59/59，最大置信度差 `5.0e-16`；
- 片段标识错配：0；
- 重复标识 `DUP-SAME-SESSION`：3 次输入对应 3 条输出；
- 跨会话冲突 `CONFLICT-CROSS-SESSION`：映射中 `session_id = null` 并列入冲突清单；
- 整段无效：2 条；仅一个有效帧：1 条，均标为不可判且不计入类别分布；
- 半精度类别差：0；最大置信度差 `2.60e-4`；
- 批大小 8/64 乱序：类别差 0、新增不可判 0、逐会话类别计数差 0。

## 1500 片段资源档

命令：

```bash
python -m gestureqc benchmark \
  --corpus artifacts/bench_1500/corpus.npz \
  --config model/model_config.json \
  --out artifacts/bench_1500/final5 \
  --records 1500 --average-length 120 \
  --batch-size-min 8 --batch-size-max 64 --max-batch-frames 32768
```

结果：

| 指标 | 实测 |
| --- | ---: |
| 片段数 / 平均帧数 | 1500 / 120 |
| 全精度耗时 | 2.006 s |
| 半精度耗时 | 1.429 s |
| 半精度加速 | 28.7% |
| 峰值 RSS | 145.7 MiB |
| 与全精度归档一致率 | 100% |
| 半精度类别不一致 | 0 |
| 半精度最大置信度差 | 3.17e-4 |
| 批大小 8/64 乱序最大置信度差 | 3.61e-5 |
| 逐会话类别计数差 | 0 |

资源判定：耗时 `≤ 360 s` 且内存 `≤ 640 MiB`，通过。

## 6000 片段混排资源档

命令：

```bash
python -m gestureqc benchmark \
  --corpus artifacts/bench_6000_mixed/corpus.npz \
  --config model/model_config.json \
  --out artifacts/bench_6000_mixed/final4 \
  --records 6000 --average-length 120 --mixed \
  --batch-size-min 8 --batch-size-max 64 --max-batch-frames 32768
```

结果：

| 指标 | 实测 |
| --- | ---: |
| 片段数 / 平均帧数 | 6000 / 120 |
| 长度范围 / 最大倍差 | 40–1200 / 30× |
| 全精度耗时 | 8.628 s |
| 半精度耗时 | 4.871 s |
| 半精度加速 | 43.5% |
| 峰值 RSS | 434.7 MiB |
| 与全精度归档一致率 | 100% |
| 半精度类别不一致 | 0 |
| 半精度最大置信度差 | 3.56e-4 |
| 批大小 8/64 乱序最大置信度差 | 5.73e-5 |
| 逐会话类别计数差 | 0 |
| 短片段单批/与长片段混批类别差 | 0 |
| 短片段单批/与长片段混批置信度差 | FP64 `2.22e-16`；FP16 `0` |

资源判定同时满足：

- 耗时 `≤ 20 min` 且内存 `≤ 768 MiB`；
- 耗时 `≤ 26 min` 且内存 `≤ 512 MiB`。

## 输出核对

- `results.jsonl` 条数等于输入片段出现次数。
- `clip_to_session.json` 保留重复出现次数；跨会话冲突不指派单一会话。
- `session_summary.json` 中 `valid_clip_count + undecidable_clip_count = total_occurrences`，且零个不可判片段被计入类别计数。
- 跨会话重复标识在映射中 `session_id = null`，并在会话统计的 `conflicting_clip_ids` / `conflicting_occurrence_count` 中显式列出。
- `manual_review.json` 的 `total` 等于 `all_invalid + single_valid_frame + fp16_unstable` 三类计数之和。
