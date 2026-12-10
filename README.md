# 瞬变通知流处理内核（GSB）

流式解析巡天系统推来的瞬变通知字节流，产出与分包边界无关的增量投影、流终态、
异常记录与未完成清单，并通过独立核对机逐条校验。仅依赖 C++17 标准库。

## 目录结构

- `SPEC.md`：自洽定义的线格式、转义/代理对词法、状态机、提交语义、异常类别、
  输出 JSONL 契约与性能指标。
- `src/json.hpp`：确定性 JSON 字符串转义（含零分配流式 `writeJStr`）。
- `src/parser.hpp` / `src/parser.cpp`：核心状态机，逐字节喂入、按行/按记录推进、
  记录在分隔行处原子提交，EOF 未闭合记录显式标记为未完成。
- `src/main.cpp`：CLI，支持 `byte`、`bytes:<n>`（任意字节数）、
  `chunk:<KiB>`（含 192 KiB 突发）三种喂入模式。
- `src/gen.cpp`：语料生成器 + 独立核对机（oracle），同时输出语料与三份期望结果，
  覆盖全部功能/故障/截断/边界场景与 6–20 MiB 性能语料。
- `verify.py`：一键验证，穷举字节边界、代理对/转义中点切断、性能与内存门限。
- `Makefile`：`make` 构建 `build/kernel` 与 `build/gen`。

## 构建与运行

```sh
make
# 解析：模式不影响结果，只影响性能特征
./build/kernel <corpus.stream> projection.jsonl final.jsonl anomalies.jsonl byte
./build/kernel <corpus.stream> projection.jsonl final.jsonl anomalies.jsonl bytes:37
./build/kernel <corpus.stream> projection.jsonl final.jsonl anomalies.jsonl chunk:192

# 生成语料与独立核对结果
./build/gen functional corpus.stream exp.projection.jsonl exp.final.jsonl exp.anomalies.jsonl
./build/gen perf       corpus.stream exp.projection.jsonl exp.final.jsonl exp.anomalies.jsonl 8

# 全量验证（正确性穷举 + 性能/内存门限）
python3 verify.py
```

## 设计要点（对应业务要求）

- 边界无关：所有状态仅在完整行/完整记录上推进，半标记、转义中途、代理对中途的
  切断都不会改变取值；记录缓冲跨块拼接，字节偏移按全局绝对位置记录。
- 延迟提交：记录在终止分隔行才整体生效，异常记录整块隔离并在新 tag 行重新同步，
  其后合法通知不受影响；EOF 未闭合记录进未完成清单，不污染有效/撤销集合。
- 撤销归属：仅作用于对应标识；已撤销目标的更新被忽略并记 `UPDATE_IGNORED`，
  只有新的完整通知能复活；不存在目标的撤销记 `REVOKE_UNKNOWN` 与审计清单。
- 更新串位防护：更新逐键落点，未指明键与其他目标保持原样。
- 异常类别：`MISSING_SEPARATOR` / `BAD_ESCAPE` / `LONE_SURROGATE` /
  `BAD_KEY` / `BAD_TAG`，均带流内绝对字节偏移。
- 性能：逐字节与 192 KiB 突发均显著超标，峰值 RSS 远低于上限（实测约 6–7 MiB）。
