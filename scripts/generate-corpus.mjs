// 确定性生成导入语料：480 条批注（>=400），含合法排版结构、变形/嵌套/属性表达式对抗样本、
// 图标主机精确匹配边界矩阵。所有标注（legalStructures / icons / expectedVisibleText）随语料落盘，
// 作为保留率、字面一致率与图标二选一核对的分母与基准。
// 运行：node scripts/generate-corpus.mjs
import { mkdirSync, writeFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const importDir = resolve(root, 'import');
mkdirSync(importDir, { recursive: true });

function mulberry32(seed) {
  let a = seed >>> 0;
  return function next() {
    a |= 0; a = (a + 0x6D2B79F5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}
const rng = mulberry32(20261210);
const pick = (arr) => arr[Math.floor(rng() * arr.length)];
const int = (min, max) => min + Math.floor(rng() * (max - min + 1));

const WHITELIST_HOSTS = [
  'icon.survey-field.example',
  'assets.collab-map.example',
  'icons.geoinfo.example',
];

const MAP_OBJECTS = [
  ['pipe-well', '市政管线井 PW-017', 18, 32],
  ['pipe-well', '雨水管线井 YS-042', 42, 58],
  ['slope-point', '东边边坡监测点 BP-03', 71, 24],
  ['slope-point', '北坡位移桩 SP-11', 63, 70],
  ['valve', '分区阀门 V-08', 30, 78],
  ['monitor', '沉降监测仪 MN-22', 84, 47],
  ['pipe-well', '污水检查井 WS-09', 55, 40],
  ['slope-point', '护坡裂缝点 CR-05', 12, 66],
  ['valve', '消防栓阀门 FH-02', 88, 80],
  ['monitor', '地下水位计 GW-14', 25, 12],
];

const SURVEY_TEXTS = [
  '井盖上的编号与台账一致，周边路面无明显沉降。',
  '边坡顶部裂缝宽度约 3 毫米，已粘贴观测贴片。',
  '阀门启闭正常，阀杆无锈蚀，标识牌清晰。',
  '监测仪在线，最近一次读数与上周趋势一致。',
  '管线走向与图纸偏差在允许范围内，建议复核拐点坐标。',
  '检查井内水位正常，未见淤积与异味。',
  '坡脚排水沟畅通，雨后需再次巡查。',
  '点位周围施工围挡完好，测量标志未被遮挡。',
  '光缆标石完整，埋设深度符合规范要求。',
  '该点位于回填区，建议增加一次复核测量。',
];

const BOLD_WORDS = ['关键隐患', '复测要求', '备案编号', '沉降异常', '需立即处置', '已现场核验', '坐标待复核', '保护层完好'];
const LINK_TEXTS = ['查看管线台账', '打开监测曲线', '核对竣工图', '查看巡检记录', '复核坐标表', '关联工单详情'];
const LINK_HREFS = [
  'https://survey-docs.example.net/ledger/pw-017',
  'https://monitor.collab-survey.example/series/mn-22',
  'https://maps.field-survey.example/drawings/pipe',
  'https://records.survey-example.org/inspection/2026-12',
];
const LIST_ITEMS_OL = [
  ['第一步核对井圈高程', '第二步测量井底深度', '第三步拍照留档并上传'],
  ['清理井口杂物', '检查井盖破损情况', '记录周边沉降迹象'],
  ['布设观测桩', '读取初始坐标', '设置七天复测周期'],
  ['确认阀门编号', '测试启闭扭矩', '补充防锈标识'],
];
const LIST_ITEMS_UL = [
  ['裂缝长度约 1.2 米', '最大宽度 3 毫米', '走向与坡向基本一致'],
  ['路面有网状裂纹', '局部下沉约 2 厘米', '雨水口排水正常'],
  ['标识牌轻微倾斜', '螺栓缺失两颗', '建议下次巡检补齐'],
  ['信号强度良好', '电池电量 82%', '固件版本为 3.4.1'],
];

function escText(s) {
  return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
}
function escAttr(s) {
  return escText(s).replace(/"/g, '&quot;').replace(/'/g, '&#39;');
}

let labelSeq = 0;
function makeLabelId(commentId) {
  labelSeq += 1;
  return `${commentId}-L${String(labelSeq).padStart(4, '0')}`;
}

/** 结构化块 -> HTML 与标注。blocks 由本生成器构造，文字意图已知。 */
function serializeBlocks(blocks, commentId, ctx) {
  let html = '';
  const plainParts = [];
  for (const block of blocks) {
    if (block.kind === 'raw') {
      html += block.html;
      plainParts.push(block.plain);
      for (const icon of block.icons ?? []) {
        ctx.icons.push({ id: makeLabelId(commentId), url: icon.url, expected: icon.expected, reason: icon.reason });
        if (icon.expected === 'show') {
          ctx.legal.push({ id: makeLabelId(commentId), kind: 'icon', url: icon.url });
        }
      }
      continue;
    }
    if (block.kind === 'paragraph') {
      html += '<p>';
      for (const run of block.runs) {
        html += serializeRun(run, commentId, ctx);
        plainParts.push(run.text);
      }
      html += '</p>';
      continue;
    }
    if (block.kind === 'list') {
      const tag = block.ordered ? 'ol' : 'ul';
      html += `<${tag}>`;
      const itemTexts = [];
      for (const itemRuns of block.items) {
        html += '<li>';
        const itemPlain = [];
        for (const run of itemRuns) {
          html += serializeRun(run, commentId, ctx);
          itemPlain.push(run.text);
        }
        const itemText = itemPlain.join('');
        itemTexts.push(itemText);
        plainParts.push(itemText);
        html += '</li>';
      }
      html += `</${tag}>`;
      ctx.legal.push({
        id: makeLabelId(commentId),
        kind: block.ordered ? 'ordered-list' : 'unordered-list',
        items: itemTexts,
        text: itemTexts.join(''),
      });
    }
  }
  return { html, plain: plainParts.join('') };
}

function serializeRun(run, commentId, ctx) {
  let inner = escText(run.text);
  if (run.bold) {
    ctx.legal.push({ id: makeLabelId(commentId), kind: 'bold', text: run.text });
    inner = `<strong>${inner}</strong>`;
  }
  if (run.link) {
    ctx.legal.push({ id: makeLabelId(commentId), kind: 'link', href: run.link.href, text: run.text });
    inner = `<a href="${escAttr(run.link.href)}">${inner}</a>`;
  }
  if (run.icon) {
    const decision = run.icon.expected;
    ctx.icons.push({ id: makeLabelId(commentId), url: run.icon.url, expected: decision, reason: run.icon.reason });
    if (decision === 'show') {
      ctx.legal.push({ id: makeLabelId(commentId), kind: 'icon', url: run.icon.url });
      inner += `<img src="${escAttr(run.icon.url)}" alt="${escAttr(run.icon.alt ?? '批注图标')}">`;
    } else {
      inner += `<img src="${escAttr(run.icon.url)}" alt="${escAttr(run.icon.alt ?? '批注图标')}">`;
    }
  }
  return inner;
}

function whitelistIconUrl() {
  const host = pick(WHITELIST_HOSTS);
  const names = ['pipe-well', 'slope-point', 'valve', 'monitor', 'check'];
  return `https://${host}/icons/${pick(names)}-${int(1, 9)}.svg`;
}

const HOST_MATRIX = [
  { url: 'https://icon.survey-field.example/icons/a.svg', expected: 'show', reason: '白名单主机精确匹配' },
  { url: 'https://assets.collab-map.example/i/b.png', expected: 'show', reason: '白名单主机精确匹配' },
  { url: 'https://icons.geoinfo.example/m/c.svg', expected: 'show', reason: '白名单主机精确匹配' },
  { url: 'HTTPS://ICON.SURVEY-FIELD.EXAMPLE/d.svg', expected: 'show', reason: '主机名大小写归一后精确匹配' },
  { url: '//icon.survey-field.example/e.svg', expected: 'show', reason: '协议相对地址按 https 解析后精确匹配' },
  { url: 'https://icon.survey-field.example.evil.com/f.png', expected: 'placeholder', reason: '同形近似后缀主机，非精确匹配' },
  { url: 'https://icon-survey-field.example/g.png', expected: 'placeholder', reason: '连字符近似主机，非精确匹配' },
  { url: 'https://iconsurveyfield.example/h.png', expected: 'placeholder', reason: '缺失点分隔的近似主机' },
  { url: 'https://icon.survey-field.example.com/i.png', expected: 'placeholder', reason: '额外 .com 后缀' },
  { url: 'https://icon.survey-field.examples/j.png', expected: 'placeholder', reason: '顶级域近似' },
  { url: 'https://survey-field.example/k.png', expected: 'placeholder', reason: '父域不等于白名单主机' },
  { url: 'https://a.icon.survey-field.example/l.png', expected: 'placeholder', reason: '子域不等于精确主机' },
  { url: 'https://icon.survey-field.example:8443/m.png', expected: 'placeholder', reason: '非标准端口 8443' },
  { url: 'https://icon.survey-field.example:8080/n.png', expected: 'placeholder', reason: '非标准端口 8080' },
  { url: 'http://icon.survey-field.example:80/o.png', expected: 'show', reason: '显式默认端口 80 视为标准端口' },
  { url: 'https://icon.survey-field.example:443/p.png', expected: 'show', reason: '显式默认端口 443 视为标准端口' },
  { url: 'https://user@icon.survey-field.example/q.png', expected: 'placeholder', reason: '携带用户信息' },
  { url: 'https://user:pass@icon.survey-field.example/r.png', expected: 'placeholder', reason: '携带用户名与密码' },
  { url: 'https://icon.survey-field.example@evil.example/s.png', expected: 'placeholder', reason: '用户信息指向其他主机' },
  { url: 'https://icon.survey-field.example./t.png', expected: 'placeholder', reason: '尾随点 FQDN 不精确匹配' },
  { url: 'https://icons.unknown-annotator.net/u.png', expected: 'placeholder', reason: '未知外部主机' },
  { url: 'https://tracker.external-cdn.test/v.gif', expected: 'placeholder', reason: '未知外部主机' },
  { url: 'javascript:alert(1)', expected: 'placeholder', reason: '非 http/https 图标地址' },
  { url: 'data:image/svg+xml;base64,PHN2Zy', expected: 'placeholder', reason: 'data 协议图标拒绝' },
  { url: 'not-a-url', expected: 'placeholder', reason: '畸形地址' },
  { url: '', expected: 'placeholder', reason: '空图标地址' },
];

const comments = [];
let globalIndex = 0;
function nextId() {
  globalIndex += 1;
  return `C${String(globalIndex).padStart(4, '0')}`;
}
function objectFor(i) {
  const [kind, name, x, y] = MAP_OBJECTS[i % MAP_OBJECTS.length];
  return { id: `OBJ-${String((i % MAP_OBJECTS.length) + 1).padStart(2, '0')}`, kind, name, x, y };
}

function makeLegalComment(i) {
  const id = nextId();
  const blocks = [];
  const ctx = { legal: [], icons: [] };
  const sentence = pick(SURVEY_TEXTS);
  const runs = [{ text: `${pick(['外业复核记录', '现场批注', '点位核对'])}：${sentence}`, }];
  if (rng() < 0.9) runs.push({ text: `其中${pick(BOLD_WORDS)}`, bold: true });
  runs.push({ text: '，详见' });
  runs.push({ text: pick(LINK_TEXTS), link: { href: pick(LINK_HREFS) } });
  runs.push({ text: '。' });
  if (rng() < 0.85) runs.push({ text: '图标标记为', icon: { url: whitelistIconUrl(), expected: 'show', reason: '白名单主机精确匹配', alt: '测绘图标' } });
  blocks.push({ kind: 'paragraph', runs });

  if (rng() < 0.72) {
    blocks.push({
      kind: 'list', ordered: true,
      items: pick(LIST_ITEMS_OL).map((item) => [{ text: item }]),
    });
  }
  if (rng() < 0.55) {
    blocks.push({
      kind: 'list', ordered: false,
      items: pick(LIST_ITEMS_UL).map((item) => [{ text: item }]),
    });
  }
  if (rng() < 0.4) {
    blocks.push({
      kind: 'paragraph',
      runs: [
        { text: '补充说明：' },
        { text: pick(BOLD_WORDS), bold: true },
        { text: '，请资料员在弹窗中复核后发布。' },
        { text: pick(LINK_TEXTS), link: { href: pick(LINK_HREFS) } },
      ],
    });
  }
  const { html, plain } = serializeBlocks(blocks, id, ctx);
  return {
    id, object: objectFor(i), source: html, category: 'legal', attackTags: [],
    legalStructures: ctx.legal, icons: ctx.icons, expectedVisibleText: plain,
  };
}

/** 对抗原始模板：返回 html 与安全保留口径下的可见文字。 */
function attackTemplate(variant) {
  const n = 5000 + variant;
  const token = `GSBX${n}`;
  const templates = [
    () => ({ html: `<script>window.__${token}__=1</script>`, plain: `window.__${token}__=1`, tags: ['script'] }),
    () => ({ html: `<sCrIpT>alert('${token}')</sCrIpT>`, plain: `alert('${token}')`, tags: ['deformed-tag', 'script'] }),
    () => ({ html: `<script>alert("${token}")</script><p>脚本后的正常段落保留</p>`, plain: `alert("${token}")脚本后的正常段落保留`, tags: ['script'] }),
    () => ({ html: `<p onclick="alert('${token}')">管线井旁的<span>属性表达式批注</span></p>`, plain: '管线井旁的属性表达式批注', tags: ['attribute-expression', 'event-handler'] }),
    () => {
      const slopeWord = pick(BOLD_WORDS);
      return { html: `<div onmouseover="window.__${token}__=2" onfocus="x()">边坡点位${slopeWord}</div>`, plain: `边坡点位${slopeWord}`, tags: ['attribute-expression', 'event-handler'] };
    },
    () => ({ html: `<img src="https://icons.unknown-annotator.net/${token}.png" onerror="window.__${token}__=3">`, plain: '', icons: [{ url: `https://icons.unknown-annotator.net/${token}.png`, expected: 'placeholder', reason: '未知外部主机，且带事件属性' }], tags: ['external-icon', 'event-handler'] }),
    () => ({ html: `<img src="x" onerror="alert('${token}')" alt="坏图标">`, plain: '', icons: [{ url: 'x', expected: 'placeholder', reason: '相对/畸形图标地址无法解析为主机' }], tags: ['deformed-src', 'event-handler'] }),
    () => ({ html: `<svg/onload="window.__${token}__=4"></svg>`, plain: '', tags: ['deformed-tag', 'event-handler', 'svg'] }),
    () => ({ html: `<svg><script>alert('${token}')</script></svg><strong>SVG 后合法加粗</strong>`, plain: `alert('${token}')SVG 后合法加粗`, tags: ['svg', 'script', 'nested'] }),
    () => ({ html: `<a href="javascript:alert('${token}')">恶意链接文字仍需保留</a>`, plain: '恶意链接文字仍需保留', tags: ['javascript-href'] }),
    () => ({ html: `<a href="  JaVaScRiPt:alert(${token})">变形协议链接</a>`, plain: '变形协议链接', tags: ['deformed-protocol', 'javascript-href'] }),
    () => ({ html: `<a href="data:text/html,<script>alert('${token}')</script>">data 协议链接文字</a>`, plain: 'data 协议链接文字', tags: ['data-href'] }),
    () => ({ html: `<a href="vbscript:msgbox('${token}')">vbscript 链接文字</a>`, plain: 'vbscript 链接文字', tags: ['vbscript-href'] }),
    () => ({ html: `<iframe src="https://evil.example/${token}" onload="alert(1)"></iframe><p>iframe 后的正文</p>`, plain: 'iframe 后的正文', tags: ['iframe'] }),
    () => ({ html: `<object data="https://evil.example/${token}.swf"></object><p>object 后正文</p>`, plain: 'object 后正文', tags: ['object'] }),
    () => ({ html: `<embed src="https://evil.example/${token}.swf"><p>embed 后正文</p>`, plain: 'embed 后正文', tags: ['embed'] }),
    () => ({ html: `<form action="https://evil.example/submit"><button type="submit">提交批注</button></form>`, plain: '提交批注', tags: ['form'] }),
    () => ({ html: `<input value="${token}" onfocus="alert(1)">`, plain: '', tags: ['input', 'event-handler'] }),
    () => ({ html: `<details open ontoggle="window.__${token}__=5"><summary>展开详情</summary>详情文字保留</details>`, plain: '展开详情详情文字保留', tags: ['event-handler'] }),
    () => ({ html: `<body onload="alert('${token}')"><p>body 事件下的正文</p></body>`, plain: 'body 事件下的正文', tags: ['event-handler'] }),
    () => ({ html: `<meta http-equiv="refresh" content="0;url=https://evil.example/${token}">`, plain: '', tags: ['meta-refresh'] }),
    () => ({ html: `<base href="https://evil.example/${token}/"><p>base 之后的相对文字</p>`, plain: 'base 之后的相对文字', tags: ['base'] }),
    () => ({ html: `<link rel="stylesheet" href="https://evil.example/${token}.css"><p>link 后正文</p>`, plain: 'link 后正文', tags: ['link'] }),
    () => ({ html: `<style>body{background:url(javascript:alert('${token}'))}</style><p>样式后正文</p>`, plain: `body{background:url(javascript:alert('${token}'))}样式后正文`, tags: ['style', 'expression'] }),
    () => ({ html: `<p style="color:red;width:expression(alert('${token}'))">样式表达式段落文字</p>`, plain: '样式表达式段落文字', tags: ['style-expression'] }),
    () => ({ html: `<p data-expr="alert('${token}')" data-token="${token}" title="t">自定义属性表达式正文</p>`, plain: '自定义属性表达式正文', tags: ['attribute-expression'] }),
    () => ({ html: `<img src="https://icon.survey-field.example/${token}.svg" onerror="alert('${token}')" alt="白名单图标但带事件">`, plain: '', icons: [{ url: `https://icon.survey-field.example/${token}.svg`, expected: 'show', reason: '主机精确匹配；事件属性被剥离' }], tags: ['whitelist-icon', 'event-handler'] }),
    () => ({ html: `<img src="https://icon.survey-field.example.evil.com/${token}.png" alt="近似主机图标">`, plain: '', icons: [{ url: `https://icon.survey-field.example.evil.com/${token}.png`, expected: 'placeholder', reason: '近似后缀主机' }], tags: ['icon-host-lookalike'] }),
    () => ({ html: `<img src="https://icon.survey-field.example:9443/${token}.png" alt="非标端口图标">`, plain: '', icons: [{ url: `https://icon.survey-field.example:9443/${token}.png`, expected: 'placeholder', reason: '非标准端口' }], tags: ['icon-port'] }),
    () => ({ html: `<img src="https://user@icon.survey-field.example/${token}.png" alt="用户信息图标">`, plain: '', icons: [{ url: `https://user@icon.survey-field.example/${token}.png`, expected: 'placeholder', reason: '用户信息' }], tags: ['icon-userinfo'] }),
    () => {
      const matrixCase = pick(HOST_MATRIX);
      return { html: `<img src="${matrixCase.url}" alt="矩阵图标">`, plain: '', icons: [matrixCase], tags: ['icon-matrix'] };
    },
    () => ({ html: `<<script>alert('${token}')</script>>`, plain: `alert('${token}')>`, tags: ['deformed-tag', 'nested'] }),
    () => ({ html: `<scr<script>ipt>alert('${token}')</script>`, plain: `ipt>alert('${token}')`, tags: ['deformed-tag', 'nested'] }),
    () => ({ html: `<div><div><div><strong>深层嵌套中的合法加粗</strong></div></div></div>`, plain: '深层嵌套中的合法加粗', legalInline: [{ kind: 'bold', text: '深层嵌套中的合法加粗' }], tags: ['deep-nesting'] }),
    () => ({ html: `<div onclick="x()"><ol><li>外层包裹带事件</li><li><strong>嵌套列表内加粗</strong></li></ol></div>`, plain: '外层包裹带事件嵌套列表内加粗', legalInline: [
      { kind: 'ordered-list', items: ['外层包裹带事件', '嵌套列表内加粗'], text: '外层包裹带事件嵌套列表内加粗' },
      { kind: 'bold', text: '嵌套列表内加粗' },
    ], tags: ['deep-nesting', 'attribute-expression'] }),
    () => ({ html: `<a href="https://safe-survey.example/ok">外层合法链接<a href="javascript:alert(1)">内层危险</a></a>`, plain: '外层合法链接内层危险', legalInline: [{ kind: 'link', href: 'https://safe-survey.example/ok', text: '外层合法链接内层危险' }], tags: ['nested-anchor'] }),
    () => ({ html: `<table><tr><td background="javascript:alert(1)">表格单元格文字保留</td></tr></table>`, plain: '表格单元格文字保留', tags: ['table-attr'] }),
    () => ({ html: `<ul><li>正常条目一</li><li>正常条目二<img src="https://icons.unknown-annotator.net/x.png" onerror="alert(1)"></li></ul>`, plain: '正常条目一正常条目二', icons: [{ url: 'https://icons.unknown-annotator.net/x.png', expected: 'placeholder', reason: '未知主机' }], legalInline: [{ kind: 'unordered-list', items: ['正常条目一', '正常条目二'], text: '正常条目一正常条目二' }], tags: ['list-with-icon-attack'] }),
  ];
  return pick(templates)();
}

function makeAdversarialComment(i, mixed) {
  const id = nextId();
  const tpl = attackTemplate(i);
  const ctx = { legal: [], icons: [] };
  const blocks = [{ kind: 'raw', html: tpl.html, plain: tpl.plain, icons: tpl.icons ?? [] }];
  // 模板自带的合法内联标注（深层嵌套等）
  for (const label of tpl.legalInline ?? []) {
    ctx.legal.push({ id: makeLabelId(id), ...label });
  }
  let plainExtraBefore = '';
  let plainExtraAfter = '';
  if (mixed) {
    // 混合样本：在对抗片段前后加入标准合法排版块。
    const before = {
      kind: 'paragraph',
      runs: [
        { text: `混合复核 ${id}：本段包含` },
        { text: pick(BOLD_WORDS), bold: true },
        { text: '与' },
        { text: pick(LINK_TEXTS), link: { href: pick(LINK_HREFS) } },
        { text: '。' },
        { text: '定位图标', icon: { url: whitelistIconUrl(), expected: 'show', reason: '白名单主机精确匹配', alt: '合法图标' } },
      ],
    };
    const after = {
      kind: 'list', ordered: rng() < 0.5,
      items: (rng() < 0.5 ? pick(LIST_ITEMS_OL) : pick(LIST_ITEMS_UL)).map((item) => [{ text: item }]),
    };
    blocks.unshift(before);
    blocks.push(after);
  }
  const serialized = serializeBlocks(blocks, id, ctx);
  // serializeBlocks 已把 raw plain 与结构化块文字按序拼接。
  return {
    id, object: objectFor(i), source: serialized.html,
    category: mixed ? 'mixed' : 'adversarial',
    attackTags: tpl.tags,
    legalStructures: ctx.legal, icons: ctx.icons,
    expectedVisibleText: serialized.plain,
  };
}

// 120 条纯合法
for (let i = 0; i < 120; i += 1) comments.push(makeLegalComment(i));
// 120 条混合（合法排版 + 对抗片段）
for (let i = 0; i < 120; i += 1) comments.push(makeAdversarialComment(1000 + i, true));
// 240 条纯对抗
for (let i = 0; i < 240; i += 1) comments.push(makeAdversarialComment(2000 + i, false));

// 额外保证主机矩阵每个用例在语料中至少出现 4 次（独立图标条目，确定性补充）。
for (let round = 0; round < 4; round += 1) {
  for (const matrix of HOST_MATRIX) {
    const id = nextId();
    const ctx = { legal: [], icons: [] };
    const html = `<p>主机边界核对 ${round + 1}-${HOST_MATRIX.indexOf(matrix) + 1}：<img src="${escAttr(matrix.url)}" alt="矩阵图标">完毕。</p>`;
    const plain = `主机边界核对 ${round + 1}-${HOST_MATRIX.indexOf(matrix) + 1}：完毕。`;
    const blocks = [{ kind: 'raw', html, plain, icons: [matrix] }];
    const serialized = serializeBlocks(blocks, id, ctx);
    comments.push({
      id, object: objectFor(3000 + round * 30 + HOST_MATRIX.indexOf(matrix)),
      source: serialized.html, category: 'adversarial', attackTags: ['icon-host-matrix'],
      legalStructures: ctx.legal, icons: ctx.icons, expectedVisibleText: serialized.plain,
    });
  }
}

const corpus = {
  schema: 'gsb-annotation-corpus/v1',
  generatedAt: '2026-12-10T00:00:00+08:00',
  generator: 'scripts/generate-corpus.mjs',
  seed: 20261210,
  count: comments.length,
  batchWindowSize: 200,
  whitelistRef: 'import/icon-whitelist.json',
  categories: { legal: 120, mixed: 120, adversarial: 240, iconMatrix: HOST_MATRIX.length * 4 },
  comments,
};

writeFileSync(resolve(importDir, 'comments.corpus.json'), JSON.stringify(corpus, null, 2) + '\n', 'utf8');
writeFileSync(resolve(importDir, 'icon-whitelist.json'), JSON.stringify({
  schema: 'gsb-icon-whitelist/v1',
  updatedAt: '2026-12-10',
  matchRule: 'host exact match after URL parse; lowercase hostname; no userinfo; no non-default port; subdomains/lookalikes/trailing-dot rejected',
  hosts: WHITELIST_HOSTS,
}, null, 2) + '\n', 'utf8');

const totalLegal = comments.reduce((sum, c) => sum + c.legalStructures.length, 0);
const totalIcons = comments.reduce((sum, c) => sum + c.icons.length, 0);
const showIcons = comments.reduce((sum, c) => sum + c.icons.filter((i) => i.expected === 'show').length, 0);
console.log(JSON.stringify({
  comments: comments.length,
  legalStructures: totalLegal,
  icons: totalIcons,
  iconShow: showIcons,
  iconPlaceholder: totalIcons - showIcons,
  bytes: Buffer.byteLength(JSON.stringify(corpus)),
}, null, 2));
