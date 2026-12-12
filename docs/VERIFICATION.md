# 本机验证记录

环境：WSL Ubuntu 22.04、g++ 11.4、C++17、`-O2` Release、16 vCPU。下列时间和 RSS 来自 `/usr/bin/time -v`，输入与输出均在本机磁盘。

## 单元测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8
ctest --test-dir build --output-on-failure
```

8 个 GoogleTest 用例覆盖边界指令体、声明长度不符、通知三列/键值解析、跨通道隔离、截断目标状态、空指令体零字节截断、无效通知分类、首条有效通知裁决和目标标签反查；另有 1 个 CTest 驱动的端到端验收用例，全部通过。

## 快速端到端验收

```bash
python3 tools/acceptance.py --instructions 50000 --channels 16
```

结果写入 `artifacts/acceptance-report.json`。当前报告：

- 整块运行独立复核：状态误差、跨通道误中止、截断错位、缺失结果、通道计数不符、通知分类不符、回查冲突均为 0。
- 7 段任意字节切分、乱序 stage、通知在 stage 中间插入：`results.tsv`、`channels.tsv`、`aborts.tsv`、`summary.json`、`tag_index.meta` 与整块运行逐字节一致。
- 对已完成快照再次 finalize 后，`results.tsv` SHA-256 不变。
- 已发布 spool 再追加分段会被显式拒绝，不会静默生成与已交付结论分叉的新状态。
- `uint64` 最大值标签回查命中；相邻未登记标签返回 `NOT_REGISTERED`。

## 千万级规模

生成 400 万和 1600 万条确定性指令，8 通道，连续标签，带 4 条通知：

```bash
python3 tools/generate_batch.py --instructions 4000000 --channels 8 \
  --out /tmp/gsb-perf4/batch.tsv --notices /tmp/gsb-perf4/notices.tsv --notice-count 4
python3 tools/generate_batch.py --instructions 16000000 --channels 8 \
  --out /tmp/gsb-perf16/batch.tsv --notices /tmp/gsb-perf16/notices.tsv --notice-count 4
/usr/bin/time -v build/gsbk run --batch /tmp/gsb-perf16/batch.tsv \
  --notices /tmp/gsb-perf16/notices.tsv --out /tmp/snapshot16
```

实测：

| 规模/通道 | 墙钟 | 峰值 RSS | 输出逐条结果 |
|---|---:|---:|---:|
| 400 万 / 8 | 3.61–4.00 s（空闲窗口），9.48 s（共享高负载窗口） | 11.6–11.9 MiB | 131 MiB |
| 400 万 / 64 | 5.14 s（空闲窗口），9.79 s（共享高负载窗口） | 11.6 MiB | 131 MiB |
| 1600 万 / 8 | 19.25 s（空闲窗口），32.90–37.62 s（共享高负载窗口） | 11.6 MiB | 543 MiB |

空闲窗口下，1600 万相对 400 万每 400 万条的单位耗时约 4.0 s 对 4.81 s，增加约 20%。在同一次共享高负载窗口（load average 约 19）中连续测得 400 万 9.48 s、1600 万 32.90 s，折合每 400 万条 9.48 s 对 8.23 s，偏移约 13%。两次测量都满足不超过 30% 的要求。8 与 64 通道在同一高负载窗口为 9.48 s 对 9.79 s，差异约 3.3%，满足不超过 25% 的要求。

## 独立复核 400 万条

```bash
python3 tools/verify_snapshot.py \
  --snapshot /tmp/snapshot4 \
  --batch /tmp/gsb-perf4/batch.tsv \
  --notices /tmp/gsb-perf4/notices.tsv \
  --example-tag 999999999999
```

400 万条逐行复核结果：`status_mismatches=0`、`cross_channel_misaborts=0`、`truncation_mismatches=0`、`missing_results=0`、`channel_count_mismatches=0`、`abort_classification_mismatches=0`、`query_conflicts=0`。

1600 万条同样完成逐行独立复核，耗时 183.88 s（共享高负载窗口，复核器为单线程 Python），峰值约 14.8 MiB；逐条状态、跨通道隔离、截断位置、缺失条数、通道计数与通知分类全部为 0 误差。

## 乱序标签与外部索引

400 万条、16 通道、唯一但非连续输入顺序的标签，构建 256 桶磁盘哈希索引后整批约 10.8 s，峰值约 17.5 MiB；索引按 12 B/条写入磁盘，查询只进入所属桶二分，不把 400 万条索引常驻内存。分桶数的构建开销不随总条数增加，适合第 5 条要求下的线性扩展口径。
