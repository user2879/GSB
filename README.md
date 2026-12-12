# 城市公共自行车调度本地内核

接收站点变更记录与查询批次，输出逐站点的可借还净量、时段内最低余量、容量越界
时段清单，并给出零容量 / 停用两类可区分的核对结论与未查询站点概览。纯 C++17
标准库实现，无第三方依赖、数据库或外部服务。

## 构建

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

产物：`build/bike_dispatch`（内核）、`build/refgen`（独立参考与数据生成工具）。

## 使用

```sh
# 生成报告（流式写盘，峰值内存最低）
./build/bike_dispatch run <records> <queries> <out_report> [--threads N]

# 与调度中心独立核算清单逐行/逐查询对账，不一致时返回非零退出码
./build/bike_dispatch verify <records> <queries> <expected_report> [--threads N]

# 独立参考工具（与内核不共享实现代码）
./build/refgen expected <records> <queries> <out> [default_capacity]
./build/refgen gen <records> <queries> <nrec> <nq> <nstations> edge|scale \
                 [seed] [span] [cap]
```

输入输出字段与确定性业务规则见 `docs/FORMATS.md` 与 `docs/DESIGN.md`。

## 关键规则（摘要）

- 查询窗口为半开 `[lo,hi)`；零长查询 `lo==hi` 显式输出并带 `ZERO_LEN`，不静默
  返回空，且与相邻端点的归属一致。
- 记录按 `(站点,秒,类型,数量,班次)` 规范化排序后重放，完全重复只计一次，任意
  到达次序结果逐字节相同。
- 停用期间的借还与启用但零容量时的借还均不计入净量，但分别记为
  `DISABLED_ACTIVITY`（撤车口径）与 `ZERO_CAPACITY`（补桩口径），两类不混同。
- 余量首次跌负在逐查询结果中以 `NEG@<秒>` 归因到具体站点与时段；批级越界清单
  按起始时刻、再按站点升序。
- 未进入某查询的站点不进入该查询结果；从未被任何查询覆盖的站点汇总到
  `OVERVIEW_UNQUERIED`，不替代逐查询输出。

## 测试与性能

```sh
ctest --test-dir build --output-on-failure   # 单元 + 边界规则
./tests/run_e2e.sh                            # 独立对账 + 确定性 + 性能门槛
```

实测（16 线程，WSL Ubuntu，`/usr/bin/time -v` 峰值常驻 RSS）：

| 规模 | 耗时上限 | 实测 | 内存上限 | 实测峰值 |
| --- | --- | --- | --- | --- |
| 50 万记录 / 500 查询 | 2.5 s | ~0.8 s | 640 MiB | ~46 MiB |
| 200 万记录 / 2000 查询 | 6 s | ~3.4–4.1 s | 512 MiB | ~186 MiB |

独立参考对账在多种子、edge/scale 与全零容量/停用病理负载下均为
`mismatch_lines=0 mismatch_queries=0`；不同线程数、批次切分与乱序输入输出
MD5 完全一致。
