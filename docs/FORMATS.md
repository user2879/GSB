# 输入 / 输出格式与使用方式

## 记录文件（records）

首行可选 `META default_capacity <整数>`，其余每行一条变更，字段以空白分隔：

```
<站点标识 u32> <秒级时间戳 i64> <类型> <数量 i32> <班次 i32>
```

- 类型取值：`RETURN` 归还、`BORROW` 借出、`ADJUST` 容量调整、`DISABLE` 停用、
  `ENABLE` 启用。`DISABLE/ENABLE` 的数量写 0。
- 允许时间戳乱序、同站同秒多次变更、相邻完全重复；空行与 `#` 注释行会被忽略。
- 也接受带 `RECORD`/`R` 前缀的显式形式。

## 查询批次文件（queries）

每行一条查询：

```
QUERY <lo i64> <hi i64> <站点标识>...
```

- 窗口为半开 `[lo,hi)`；`lo == hi` 即零长查询，结果显式带 `ZERO_LEN`。
- 站点列表可只覆盖部分站点；支持单站点、全区（列出全部站点）、零长等情形。

## 报告文件（report）

```
BIKE_DISPATCH_REPORT
META stations=.. records=.. duplicates=.. queries=..
QUERY <序号> <lo> <hi> [ZERO_LEN]
S <站点> net=<净量> min=<窗口内最低余量> [NEG@<首次跌负秒>]
V <越界段数> [<起>,<止>) ...
...
GLOBAL_VIOLATIONS
GV <站点> <起始> [<起始>,<止>|OPEN)
REVIEW_CHECKLIST
RC ZERO_CAPACITY|DISABLED_ACTIVITY <站点> <秒> <类型> qty=.. shift=.. conclusion=EXCLUDED_FROM_NET
OVERVIEW_UNQUERIED
OV <站点> events=.. net=.. final=.. min=.. [ever_disabled] [ever_zero_capacity]
END_REPORT
```

## 命令

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

# 生成报告（流式写盘，内存最低）
./build/bike_dispatch run <records> <queries> <out_report> [--threads N]

# 与调度中心独立核算清单逐行对账，非零退出码表示存在不一致
./build/bike_dispatch verify <records> <queries> <expected_report> [--threads N]

# 独立参考工具：朴素重放生成期望报告 / 合成数据
./build/refgen expected <records> <queries> <out> [default_capacity]
./build/refgen gen <records> <queries> <nrec> <nq> <nstations> edge|scale [seed] [span] [cap]
```

## 测试与性能

```sh
ctest --test-dir build --output-on-failure   # 单元 + 边界规则测试
./tests/run_e2e.sh                            # 独立对账 + 确定性 + 性能门槛
```

性能门槛（`/usr/bin/time -v` 峰值常驻 RSS，整批从开始处理到结果就绪）：

- 小规模档（≤50 万记录、≤500 查询）：≤2.5 s、≤640 MiB。
- 其余规模（含 200 万记录、2000 查询）：≤6 s、≤512 MiB。

实测（16 线程，本机 WSL）：小规模约 0.85 s / 46 MiB；200 万规模约 3.5–4.1 s /
186 MiB，均有充足余量，且未通过少返站点、合并查询或省略越界清单换取指标。
