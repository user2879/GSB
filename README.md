# GSB 多通道指令迁移内核

这是一个 C++17/CMake/GoogleTest 实现的多通道批处理内核。它按通道迁移指令批次，应用通道内的中止通知，输出逐指令最终状态、逐通道完成/已中止/未启动计数、通知分类结论和按标签序号回查的不可变快照。

实现重点：

- 中止按通道隔离；截断目标指令记为 `aborted`，同通道更早的指令保持 `completed`，更晚的指令记为 `not_started`。
- 指向不存在通道、目标序号不存在、目标属于别的通道、缺少截断位置和截断位置超出指令体的通知都有显式结论，且不会污染其他通道。
- 批次可以按任意字节区间分块、乱序暂存；整块运行与分块运行的业务输出逐字节一致。
- finalize 使用临时目录整体完成后原子改名。已经完成的快照不会被后续 finalize 改写，回查结果始终来自该快照。
- 非连续标签走固定 256 桶的磁盘哈希索引，桶内小规模排序；稠密连续标签走常量内存仿射索引。逐指令输出和逐通道汇总都是流式生成。
- 空指令体、单字节、连续重复指令、`uint64` 全范围标签均可登记和回查；未知标签返回明确的 `NOT_REGISTERED`。

## 构建与测试

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

快速端到端验收会生成确定性样本，分别做整块运行和 7 段乱序字节分块运行，独立复核状态/截断/计数/通知分类，并验证回查与重复 finalize 不改写：

```bash
python3 tools/acceptance.py --instructions 50000 --channels 16
```

报告写入 `artifacts/acceptance-report.json`。业务协议见 [docs/FORMAT.md](docs/FORMAT.md)，本机实测见 [docs/VERIFICATION.md](docs/VERIFICATION.md)。

## 快速运行

```bash
build/gsbk run \
  --batch batch.tsv \
  --notices aborts.tsv \
  --out snapshot

build/gsbk query --out snapshot --tag 104
```

输入批次示例：

```text
# channels=8
0	100	1	8	0011223344556677
1	101	2	4	deadbeef
0	102	1	-
1	103	2	1	ff
```

通知示例，第一列是通知到达顺序，第三列是目标指令的 1-based 全局登记序号：

```text
# announce_seq channel target_order truncate_pos
1	0	5	2
2	7	999	65
```

第一条把通道 0 的第 5 条指令在 2 B 处中止；第二条截断位置超出目标指令体，输出 `TRUNCATE_POSITION_OUT_OF_RANGE`，不影响状态。

## 分块暂存

字节区间可带文件偏移乱序到达：

```bash
build/gsbk stage --spool spool --chunk part-2.bin --offset 8388608
build/gsbk stage --spool spool --chunk part-0.bin --offset 0
build/gsbk abort --spool spool --file aborts.tsv
build/gsbk stage --spool spool --chunk part-1.bin --offset 4194304
build/gsbk finalize --spool spool --out snapshot
```

`--offset` 表示该块在原始批次字节流中的起始偏移。finalize 会校验所有块首尾相接、无重叠无空洞。也可以省略 `--offset` 并使用 `--append`，此时按 stage 调用顺序拼接。

最终快照包含：

- `results.tsv`：每条登记指令一行，含全局序号、标签、通道、超时档位、指令体字节数、最终状态和截断位置。
- `channels.tsv`：逐通道 `completed`、`aborted`、`not_started` 与总数。
- `aborts.tsv`：每条通知的显式分类结论及目标指令信息。
- `summary.json`：全局计数、有效截断点和批次摘要。
- `results.bin` / `tag_index.bin` / `tag_index.meta`：紧凑回查数据。
- `COMPLETE`：原子发布标记；没有该标记的目录不会被当作可用快照。

## 性能口径

本机 8 通道、连续标签、含通知的实测：

| 指令数 | 整批墙钟 | 峰值 RSS |
|---:|---:|---:|
| 400 万 | 3.6–4.0 s（空闲）/ 9.5 s（共享高负载） | 约 12 MiB |
| 1600 万 | 19.3 s（空闲）/ 32.9–37.6 s（共享高负载） | 约 12 MiB |

1600 万相对 400 万每 400 万条的单位耗时约增加 20%，低于 30% 的允许偏移。400 万条、64 通道与 8 通道的重复运行落在同一波动范围内。详细命令与结果见 [docs/VERIFICATION.md](docs/VERIFICATION.md)。
