# RailReveal 运行揭示跨块整流内核

面向机务段出库前核对场景的 C++17 流式整流工程：以任意大小字节块为唯一输入，跨推送缝续接命令、中文站名和反斜杠转义，完成限速/封锁区段解析、更正与撤销净结算、重复登记仲裁、错误定位和当班清单输出。

完整协议、偏移口径、结算规则、语料设计和实测指标见 [`docs/PROTOCOL.md`](docs/PROTOCOL.md)；原始题面保存在 [`docs/TASK.md`](docs/TASK.md)。

## 快速开始

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure

python3 tools/generate_corpus.py
python3 tools/acceptance.py

# 或一键执行构建、单测、语料生成和四形态验收
bash tools/run_acceptance.sh
```

单次整流：

```bash
./build/rail_rectify work/corpus/max/stream.reveal ./out-max burst:256k
```

到达模式支持 `byte`、`bytes:16`、`chunk:4096`、`burst:256k`，以及通用 `bytes:N` 和 `chunk:<KiB>`。

## 主要产物

- `include/railrect/` 与 `src/`：字节增量解析器、转义/里程/中文规范化、更正撤销账本、JSON/文本输出和 CLI。
- `tests/`：13 个 GoogleTest，覆盖转义代理对、非法偏移、四种切分一致性、未闭合、命令边界、更正/撤销/同 ID 再登记、重复登记和损坏隔离。
- `tools/generate_corpus.py`：确定性生成 `functional`、`min`（9 MiB/600 命令）、`max`（32 MiB/2000 命令）语料及独立 Python 期望账本。
- `tools/acceptance.py`：16 次运行的零差异比较、四形态 SHA-256 一致性、`U+FFFD` 扫描和性能组合判定；报告写入 `work/acceptance/report.json`。

## 验收口径

- 四种规定形态的 `ledger.jsonl`、`dispatch.jsonl`、`findings.jsonl` 与独立核对清单零业务差异，且跨形态哈希一致。
- 有效清单只包含当前最终承认的结构完好 REVEAL；旧限速、已撤销命令、重复旧份、更正/撤销包装和损坏命令均有显式账本结论。
- 三类异常分别输出 `UNCLOSED_COMMAND`、`ILLEGAL_ESCAPE`、`INVALID_SECTION_LIST` 及绝对字节位置。
- `bash tools/run_acceptance.sh` 最终完整通过 13 个 GoogleTest 和 16 次四形态/额外切分验收。性能按题面组合择一判定：所选第 7 项低内存组合在 min/max 全部形态下均满足 `>=26 MiB/s`、`RSS<=160 MiB`、P99 `<=40 ms`；安静复测的 32 MiB/2000 命令/256 KiB 突发形态可达约 `67 MiB/s`、RSS 约 `38.5 MiB`、P99 约 `28 µs`，同时满足第 6 项 `55 MiB/s`、`384 MiB`、`18 ms`。

当前环境未挂载题面声称的外部真实语料；本仓库使用与题面语义同构的确定性 `RailReveal/1` 语料完成端到端验证。若后续提供真实调度中心报文，可在解析器前增加格式适配器，核心整流与验收逻辑不变。
