# 标本协作平台 UTF-8 入库校验内核

一个无第三方运行时依赖的 C++17/CMake 校验内核，用于对物种名、产地、备注、采集人四类字段做逐字段 UTF-8 良构判定、首个非法序列分类、字段内字节定位、拒收查询和批次统计。

## 交付范围

- `specfmt`：流式校验、稀疏索引、按批次/记录查询、TSV/JSONL 导出和期望结果核对。
- `specfmt_gen`：生成符合 `SpecimenField/1` 的批次档案，以及由独立记账路径产生的协作机构期望结论流。
- `specfmt_tests`：分类、边界、任意切分、序列化、路径切分和随机差分测试。
- `tools/acceptance.py`：从生成数据开始执行功能、切分、查询、资源档和时延验收。
- `docs/PROTOCOL.md`：字段封装、判定、偏移、结果文件和资源测量口径。

初始工作区只包含题面，没有附带实际批次档案或期望清单。因此本工程把双方共同口径固化为 `SpecimenField/1`，并提供独立生成器和期望流；接入方若已有不同的长度端序、长度含义或字段标识，可使用 CLI 兼容开关，业务判定语义不变。

## 构建

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

未显式指定构建类型时，CMake 默认使用 `Release`。核心路径不依赖 `-march=native`；x86-64 上使用基线 SSE2 加速连续三字节字符，其他平台自动回退到标量路径。

## 快速使用

```bash
# 生成本地档案和协作机构期望结论
./build/specfmt_gen --out /tmp/spf-tiny --tier tiny --seed 101

# 整批校验
./build/specfmt validate \
  --out /tmp/spf-tiny/result \
  --input /tmp/spf-tiny/batches \
  --chunk-size 4MiB

# 与独立期望流逐条核对
./build/specfmt verify \
  --results /tmp/spf-tiny/result \
  --expected /tmp/spf-tiny/expected

# 按批次和 1-based 记录号查回拒收依据
./build/specfmt query \
  --results /tmp/spf-tiny/result \
  --batch batch-000.spf --record 1

# 导出查询侧结论
./build/specfmt export \
  --results /tmp/spf-tiny/result \
  --format tsv --batch batch-000.spf --limit 5
```

`validate` 的默认协议为：

- 一条记录由四个连续帧组成，字段标识依次为 `1=species`、`2=locality`、`3=notes`、`4=collector`。
- 每帧为 `4-byte big-endian total length + 1-byte numeric tag + text body`。
- `total length` 包含 4 字节长度和 1 字节字段标识。
- 字段偏移为字段文本内从 0 开始的字节偏移，只记录首个非法序列。
- 多个输入文件按命令行顺序首尾相接；目录输入按文件名排序。

完整格式和边界定义见 `docs/PROTOCOL.md`。

## 判定结果

非法序列类别：

| 数值 | 名称 | 中文名 | 含义 |
|---:|---|---|---|
| 0 | `none` | 无 | 没有非法序列 |
| 1 | `truncated` | 截断 | 字段在某个多字节序列结束前结束 |
| 2 | `overlong` | 过长编码 | 使用超过必要长度的编码 |
| 3 | `surrogate` | 代理对编码 | 编码 UTF-16 代理区码点 |
| 4 | `orphan_continuation` | 孤立续字节 | 首字节为 `0x80..0xbf` |
| 5 | `invalid_continuation` | 非法续字节 | 续字节不在 `0x80..0xbf` |
| 6 | `invalid_lead` | 非法首字节 | 未定义的首字节 |
| 7 | `out_of_range` | 码点越界 | 超过 Unicode 码点范围 |

字段边界状态：

- `empty`：声明长度为零的合法空值。
- `single_byte`：长度恰好为 1，再按该字节的 UTF-8 结果判定良构或非法。
- `bom_prefixed`：字段以 UTF-8 BOM 开头；BOM 是字段数据，不剥离，也不视为非法。
- `partial`：整批文件结束时，字段体只送达一部分，结论为 `unfinished`。
- `missing`：记录尚未开始的字段，结论为 `unfinished`。
- `normal`：其他已完整送达字段。

记录状态：

- `complete`：四个字段帧均已完整结束。
- `unfinished_tail`：整批末尾记录未完成；查询侧业务状态为 `unfinished_draft`，不会被当作空值或可入库记录。

## 结果目录

- `records.bin`：`compact-v2` 逐记录结论流，不含字段正文；保留四字段的 verdict、boundary、category、length、offset 和记录状态。
- `record_index.bin`：每 4096 条记录一个稀疏偏移，支持从批次和记录号定位而不重扫档案。
- `batches.tsv`：批次字节数、记录范围、完整/未完成记录数、字段计数和类别计数。
- `category_counts.tsv`：每批每类别的条数，以及最多三个实际出现位置；类别条数之和等于该批 `invalid_fields`。
- `summary.json`：全局计数、输入字节、吞吐、峰值 RSS、协议参数和结果编码信息。
- `rejects.tsv`：默认不生成；使用 `--write-rejects` 时才物化，查询和导出仍是规范拒收视图。

## 生成器档位

```bash
./build/specfmt_gen --out DIR --tier tiny        # 2 x 64 KiB
./build/specfmt_gen --out DIR --tier functional  # 4 x 256 KiB
./build/specfmt_gen --out DIR --tier medium      # 16 x 16 MiB
./build/specfmt_gen --out DIR --tier large       # 8 x 80 MiB, 640 MiB
./build/specfmt_gen --out DIR --tier latency     # 1 x 128 MiB
```

可用 `--files`、`--mib-per-file`、`--seed` 和 `--truncate none|partial_field|missing_fields|partial_header` 调整。生成器覆盖 ASCII、中文、补充平面字符、空字段、单字节字段、BOM、全部非法类别和三种末尾截断形态。

## 完整验收

```bash
python3 tools/acceptance.py
# 或
cmake --build build --target acceptance
```

验收脚本会重新构建并运行单元测试、生成数据、使用 `1/3/17/4096/4MiB` 切分校验、把档案切成 150 个任意位置分片后复核、检查拒收查询和类别代表位置，并运行 256 MiB、640 MiB、16 MiB 单批和 128 MiB 单批负载。报告写入 `/tmp/specfmt-acceptance/acceptance-report.json`。

本机一次完整验收结果：

| 负载 | 输入 | 吞吐 | 峰值 RSS | 单批最坏时延 | 允许组合 |
|---|---:|---:|---:|---:|---:|
| `medium` | 256.0 MiB | 299.7 MiB/s | 18.31 MiB | 0.413 s | 1 |
| `large` | 640.0 MiB | 127.1 MiB/s | 18.21 MiB | 0.413 s | 1 |

允许组合 1 为：峰值 RSS 不超过 192 MiB、吞吐不低于 100 MiB/s、单批时延不超过 2.0 s。两档同时满足第 4 项外沿界限：256 MiB 档吞吐不低于 180 MiB/s、RSS 不超过 384 MiB；640 MiB 档吞吐不低于 120 MiB/s、RSS 不超过 448 MiB。吞吐会随页面缓存和存储状态波动；验收脚本在每个计时负载前生成对应输入并执行 `os.sync()`，避免把语料生成后的脏页回写计入校验时延。

## 实现要点

- 输入按文件顺序处理；允许在长度字段、字段标识和多字节序列内部任意切开。
- `Utf8Validator` 跨 `feed()` 保持剩余续字节状态，`finish()` 只在声明字段边界调用。
- 合法完整序列直接消费，连续中文使用 SSE2 一次检查五个三字节字符；非法路径回退到标量状态机以保持首个错误的精确类别和偏移。
- 输入使用三缓冲读取流水线：读取线程顺序读入给定 `--chunk-size` 的块，解析线程按同一块顺序消费，除末尾缓冲外不重复复制，不把整个累计档案装入内存；内部单槽上限 16 MiB，以免异常大的切分参数突破内存组合。
- `compact-v2` 约为每记录十余字节，避免按 64 字节逐行落盘放大写放大。
- 查询先由 `batches.tsv` 定位批次和全局记录号，再由稀疏索引定位记录块，最多解码 4096 条摘要即可返回。

## 兼容参数

```text
--endian be|le
--length-mode total|body
--tag-mode numeric|ascii
--chunk-size SIZE
--max-frame SIZE
```

业务判定、类别编号和字段内偏移语义不随这些封装参数改变。
