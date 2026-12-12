# rsdiag

`rsdiag` 是面向拒绝采样听阈批次的质量诊断工具。它逐批读取被试分组、测试轮次、
提议尺度、目标形状、请求次数和接受样本，计算可复核的接受率、有效样本量、
中心量与区间，并给出可引用/需重抽裁决。非可引用批次会保留在独立队列中，不会
进入主题听阈估计。

实现重点：

- 流式读取 JSON Lines、顶层 JSON 数组和 `{"batches": [...]}` 包装格式，单批
  20 万个接受值也不会把整份输入读入内存。
- 逐批计算接受次数、接受率、样本数、有效样本量、均值和 Student-t 均值区间。
- 零接受、单接受样本、常量/极窄区间、定义域端点和低接受率分别有显式标志与
  专门结论。
- 只有可引用批次参与被试分组和整体的主题估计；不可引用批次仍逐条出现在
  `non_citable_batches` 与 `resample_queue` 中。
- 提议尺度和目标形状不参与接受率或分布摘要计算，因此二者按同一正系数联合
  缩放时结论保持不变。
- 可与研究组核定清单逐字段比较，输出各类不一致批次数和最大相对误差。
- 支持 `compare` 检查缩放一致性和重新切分后的分组/整体中心量一致性。

## 构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DRSDIAG_BUILD_TESTS=ON
cmake --build build -j 8
ctest --test-dir build --output-on-failure
```

GoogleTest 已安装时直接使用；未安装时 CMake 会通过 `FetchContent` 获取。

## 快速开始

```bash
# 生成一套可重复的本地示例
./build/rsdiag synth --out-dir samples/demo \
  --batches 60 --requested 20000 --accepted-cap 500 --seed 7

# 诊断并与核定清单比较；不一致时返回 1
./build/rsdiag check \
  --batches samples/demo/batches.ndjson \
  --ledger samples/demo/ledger.jsonl \
  --config samples/demo/config.json \
  --out samples/demo/report.json
```

最小批次记录：

```json
{"batch_id":"B1","subject_group":"G1","round":1,"proposal_scale":1.5,
 "target_shape":2.0,"requested_samples":10000,"accepted_values":[48.1,51.2,49.7]}
```

完整字段、别名、统计定义、裁决顺序和输出格式见 [docs/USAGE.md](docs/USAGE.md)。
原始验收要求保存在 [docs/SPEC.md](docs/SPEC.md)。

## 验证

```bash
./build/rsdiag selftest
ctest --test-dir build --output-on-failure
```

当前压力测试口径：900 批、每批 200000 次请求、约 1.08 GiB JSONL 输入，`check`
端到端约 23.2 s，峰值常驻内存约 11.5 MiB。该结果同时满足
`<=60 s / <=768 MiB`，并落在 `<=30 s / <=1024 MiB` 组合内。实际耗时取决于
文件系统和 CPU。

## 退出码

- `0`：诊断成功；`check` 模式下所有启用的检查通过。
- `1`：`check` 发现清单不一致或输出存在非有限指标。
- `2`：输入、解析或运行时错误。
- `64`：命令行用法错误。
