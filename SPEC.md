# rootembed 输入输出契约

本文件固定本交付物的文件格式、去重口径、词频归属、状态字段和错误码。实现默认只依赖
Python 3.10+ 与 NumPy；若输入/输出显式使用 `.pt`/`.pth`，才按需导入 PyTorch。

## 1. 命令行入口

```bash
python -m rootembed run \
  --corpus data/sample/corpus_all.jsonl \
  --config model/model_config.json \
  --old-embeddings model/old_embeddings.npz \
  --vocab data/sample/vocab_final.json \
  --word-counts data/sample/word_counts.json \
  --out artifacts/state.npz \
  --report artifacts/report.json
```

`run`（别名 `extend`、`continue`）完成一个事务性续训批次。所有输出在批次完整计算并通过
边界检查后才原子替换；任何错误都不会改动已有 `--out` 状态文件。

常用选项：

- `--state-in previous.npz`：继续上一批在线词表与首提交历史。
- `--vocab-mode auto|full|new`：`auto` 在“完整最终词表”和“只给新增词条”之间自动判断。
- `--strict-word-counts`：逐词计数文件不一致时以 `E_WORD_COUNT_MISMATCH` 拒绝。
- `--no-limit-check`：仅供 parity 实验；正常业务批必须保留默认限制。
- `--report`：逐样本结论文件；省略时写到 `--out` 的同名 `.report.json`。

## 2. 语料 JSONL

一行一个 JSON 对象。规范字段如下；括号内是已接受的常见别名。

```json
{
  "sample_id": "P00017-2026-11-A-R0",
  "plant_id": "PLANT-00017",
  "observation_batch": "2026-11-A",
  "frequency_tag": "weekly",
  "growth": [0.51, 0.56, null, 0.63],
  "mask": [true, true, false, true],
  "description": "根系发达 newa_0003 old_0011"
}
```

- `plant_id`（`plant_no`/`plant`/`植株编号`）：必填，按原字符串去首尾空白保存。
- `observation_batch`（`batch`/`batch_id`/`观测批次`）：必填。
- `growth`（`sequence`/`growth_sequence`/`values`/`生长序列`）：长度不超过 512 的数值数组；
  可写成 JSON 数组、逗号/空白分隔文本，或 `{values, mask}` 对象。`null`、NaN、无穷视为缺测。
- `mask`（`valid_mask`/`observation_mask`）：与序列等长的布尔数组；缺测位不参与任何统计。
- `frequency_tag`（`frequency`/`freq`/`观测频率标记`）：可选，默认 `__default__`。
- `description`（`text`/`desc`/`根系描述`）：可选字符串；也接受字符串数组或 `{text, tokens}`。
- `tokens`（`description_tokens`/`words`）：可选，显式给出描述的词序列；优先级最高。
- `sample_id`（`record_id`/`id`）：可选；未给时生成本批稳定的 `S000001` 形式编号。
- `missing_sequence: true`：强制把该样本按“整段观测缺失”处理。

### 去重

业务身份固定为 `(plant_id, observation_batch)`。按语料到达顺序，第一次出现的样本保留；
同一身份的后续样本一律记为 `MERGED`，并指明首次提交样本的 `sample_id`、原批次下标和
持久化历史位置。重复样本不进入序列编码、词频、新词行贡献或历史快照。

### 分词

默认 `tokenizer.mode = "auto"`：

1. 若样本带 `tokens`，直接按该列表计出现次数。
2. 有空白/标点时按空白与标点切词。
3. 无空白的中日韩文本若能被最终词表切分，则按最长词匹配；否则保留为单个词块。

也可在模型配置中设置 `tokenizer.mode` 为 `whitespace`、`unicode`、`char`、`regex` 或
`vocab_scan`。历史快照保存原始描述与显式词列表，后续词表扩充会重放同一批首提交历史，
因此“两次扩充”和“一次扩充”不会因加入新词的先后而改变最终归属。

## 3. 固定模型配置

JSON/YAML 至少给 `embedding_dim`（也接受 `dim`、`d_model`、`embedding_size` 等）。实现会：

1. 由固定 `seed` 构造确定性的序列编码器；若配置给出 `sequence_encoder.layers` /
   `encoder.layers` 的显式权重，则严格按给出的线性层和激活函数执行。
2. 用掩码后的有效生长点计算均值、标准差、首末值、斜率、平均差分、极值、缺失比例等特征。
3. 注入由 `frequency_tag` 决定的确定性频率特征，输出维度为 `embedding_dim` 的状态向量。
4. 旧词行只读；新词行由初始化向量和该词在首提交历史中的状态向量做闭式加权平均得到。

新词行公式（`lr = new_word_learning_rate`）：

```text
row[word] = (1 - lr) * deterministic_init(word) + lr * mean(context of every occurrence)
```

该公式对样本顺序和批次切分只依赖逐词充分统计量，故分两次扩充与一次扩充等价。

## 4. 旧词归档

`--old-embeddings` 支持 `.npz`、`.npy`、`.pt`/`.pth`、`.json` 和纯文本矩阵。推荐 `.npz`：

```text
vocab              [O] Unicode 数组，按行排列
embeddings         [O, D] 数值矩阵
old_vocab_size     [1] 可选；缺省为 min(len(vocab), embeddings.shape[0])
config_json        可选；固定模型配置的规范 JSON
```

`--vocab` 可以是完整最终词表或仅新增词条。旧词必须始终位于最终词表前 `O` 行；实现不会
重排、覆盖或用新词初始化值改写任何一个旧行。

若归档没有内嵌词表（例如裸 `.npy`），用 `--old-vocab old_vocab.json` 给出旧词顺序。
归档内嵌词表优先于 `--old-vocab`，因此误把最终词表传给 `--vocab` 也不会改变旧词身份。

## 5. 逐词出现计数文件

支持 JSON 对象 `{word: count}`、JSON 数组 `[{word, count}, ...]`、JSONL、TSV/空白两列文本
及 `.npz` 的 `vocab + counts`。对新词行同时比较本批出现次数、本批含词样本数、累计出现次数
与累计含词样本数；只要独立记录匹配其中一种合法口径即通过。`--strict-word-counts` 对新词
不匹配转为业务错误。计数文件若只覆盖归档旧词，则旧词对照仅作为参考提示，不干扰新词行验收。

## 6. 输出嵌入状态

默认 `.npz`，键如下：

```text
vocab                        最终词表，旧词前缀位置不变
embeddings                   [V, D] 最终嵌入矩阵
old_vocab_size               旧词行数 O
old_embeddings               [O, D] 旧行快照
token_counts                 [V] 每个词在首提交历史中的出现次数
token_sample_counts          [V] 每个词在首提交历史中的含词样本数
token_sums                   [V, D] 每个词出现时所对应状态向量之和
history_plant_ids            首提交历史植株编号
history_batch_ids            首提交历史观测批次
history_sample_ids           首提交历史样本编号
history_descriptions         首提交历史原始描述
history_tokens_json          显式词列表（无则为空串）
history_frequency_tags       频率标记
history_missing_sequence     整段观测缺失标记
history_description_present  描述是否存在
history_source_index         首次提交时的批内下标
history_contexts             [H, D] 每个首提交样本的冻结状态向量
meta_json                    规范 JSON 元数据（含配置指纹与上批汇总）
```

`embedding_state == (vocab, embeddings)` 是下游直接使用的部分；其余数组是审计和继续扩充
所需的充分统计量。`.pt` 输出保存同名键；`.npy` 只写出 `embeddings`，审计信息仍在
`.report.json` 与 `.manifest.json` 中。每次成功写出还会在状态旁生成
`<stem>.vocab.json`，按行顺序给出完整最终词表，便于只读取裸矩阵的下游恢复映射。

## 7. 逐样本结论与业务汇总

`report.json` 的 `decisions` 按语料顺序覆盖全部原始行，每条且仅一条，`decision` 为：

- `TRAINED`：首次提交且存在有效生长观测；进入序列训练。
- `MERGED`：重复提交；`duplicate_of` 指向首次提交，`contributes_to_word_frequency = false`。
- `MISSING_SEQUENCE`：首次提交但整段观测缺失；`description_in_word_frequency` 区分描述是否
  仍进入词频。

`summary` 固定包含：

```text
raw_samples, trained_samples, merged_samples, missing_sequence_samples,
new_words_this_batch, final_vocab_size, new_vocab_size, old_vocab_size,
empty_description_samples, new_word_only_description_samples,
missing_sequence_description_counted, missing_sequence_description_skipped
```

并恒有：

```text
trained_samples + merged_samples + missing_sequence_samples == raw_samples
```

`updates` 中：

- `new_word_update_counts`：本批每个新词在描述中的出现次数（重复提交已排除）。
- `new_word_sample_counts`：本批描述中含该词的首提交样本数。
- `new_word_cumulative_update_counts` /
  `new_word_cumulative_sample_counts`：最终新词行实际使用的累计充分统计量。

## 8. 资源与拒绝语义

默认限制：一批原始样本 `<= 12000`，相对上一状态新增词条 `<= 2000`。超出任一项时：

1. 不写出新状态、报告或清单；
2. 返回业务码 `E_BATCH_TOO_LARGE`，退出码 3；
3. 已有状态文件保持原样，可继续作为下一批的 `--state-in` 或旧词归档使用。

满规模 12000 条 × 512 点、3000 旧词 + 2000 新词、`embedding_dim=64` 的实测结果见
`artifacts/bench_full/summary.json`。

## 9. 错误码

| 业务码 | 含义 |
| --- | --- |
| `E_BATCH_TOO_LARGE` | 样本数或本批新增词数超过上限 |
| `E_INVALID_CORPUS` | JSON/字段/掩码等语料错误 |
| `E_SEQUENCE_TOO_LONG` | 单个生长序列超过 512 点 |
| `E_INVALID_CONFIG` | 模型配置缺失、维度不符或与续训状态指纹不同 |
| `E_INVALID_VOCAB` | 词表重复、缩容或结构非法 |
| `E_INVALID_ARCHIVE` | 归档矩阵/旧词表/shape 非法 |
| `E_INVALID_STATE` | 续训状态损坏或写出参数非法 |
| `E_WORD_COUNT_MISMATCH` | 严格模式下逐词计数与独立记录不一致 |
| `E_OPTIONAL_DEPENDENCY` | 当前解释器没有读取/写出 `.pt` 所需的 PyTorch |
