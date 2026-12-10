# 导入目录（本地材料，全部为本地文件）

本目录对应任务描述中的“导入目录”，包含三类输入材料：

1. `comments.corpus.json` —— 标注员整理的批注语料，共 **584 条**（要求不少于 400）。
   - `category=legal` 120 条：正常加粗、有序/无序列表、行内链接、白名单内嵌图标；
   - `category=mixed` 120 条：合法排版与对抗片段同条出现；
   - `category=adversarial` 240 条：变形标签、深层嵌套、属性内表达式、脚本/协议向量；
   - 另有 104 条图标主机边界矩阵条目（26 种地址 × 4 轮）。
   - 每条带 `legalStructures`（合法结构标注，保留率分母，共 1114 个结构单位）、
     `icons`（全部图标条目及 `show`/`placeholder` 确定结果，共 390 条）、
     `expectedVisibleText`（逐字可见文字基准）。
   - 语料由 `../scripts/generate-corpus.mjs` 用固定种子确定性生成，可随时重跑复现。
2. `icon-whitelist.json` —— 图标外链主机白名单（3 个主机，主机精确匹配）。
3. `legacy/` —— 导入时旧地图注释页面的故障构建配置、旧危险渲染写法与旧公开产物中的内部引用清单，
   作为整改与发布范围核对的特征与证据；根目录工程即整改后的交付站点。

权威数据经 `npm run sync:data` 复制到 `public/data/`，Vite 构建时进入 `dist/data/`，
公开站点离线即可加载全部批注。
