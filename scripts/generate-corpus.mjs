import { mkdir, writeFile } from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

const GATES = [
  ['GATE-01', '上游节制闸'],
  ['GATE-02', '北干渠分水闸'],
  ['GATE-03', '南干渠进水闸'],
  ['GATE-04', '东泄洪闸'],
  ['GATE-05', '西排涝闸'],
  ['GATE-06', '中心枢纽闸'],
  ['GATE-07', '支渠一号闸'],
  ['GATE-08', '支渠二号闸'],
  ['GATE-09', '沿岸退水闸'],
  ['GATE-10', '下游控制闸'],
  ['GATE-11', '生态补水闸'],
  ['GATE-12', '应急分洪闸'],
  ['GATE-13', '泵站前池闸'],
  ['GATE-14', '船闸上游闸'],
  ['GATE-15', '船闸下游闸'],
  ['GATE-16', '东环节制闸'],
  ['GATE-17', '西环节制闸'],
  ['GATE-18', '南湖调蓄闸'],
  ['GATE-19', '北湖调蓄闸'],
  ['GATE-20', '城区景观闸'],
  ['GATE-21', '农田灌溉闸'],
  ['GATE-22', '湿地进水闸'],
  ['GATE-23', '湿地退水闸'],
  ['GATE-24', '尾水监测闸'],
];

const STATIONS = ['北渠站', '南渠站', '东枢纽站', '西排涝站', '中心站', '湖区站', '城区站', '灌区站'];
const SHIFTS = ['早班', '中班', '夜班', '交接班'];

function mulberry32(seed) {
  let state = seed >>> 0;
  return () => {
    state += 0x6d2b79f5;
    let value = state;
    value = Math.imul(value ^ (value >>> 15), value | 1);
    value ^= value + Math.imul(value ^ (value >>> 7), value | 61);
    return ((value ^ (value >>> 14)) >>> 0) / 4294967296;
  };
}

function bytes(value) {
  return Buffer.byteLength(value, 'utf8');
}

function readPositiveInteger(value, fallback) {
  const parsed = Number(value);
  return Number.isInteger(parsed) && parsed > 0 ? parsed : fallback;
}

function padToTarget(template, targetBytes) {
  const cap = 32768;
  let output = template;
  let line = 1;
  while (bytes(output) < targetBytes && bytes(output) < cap) {
    const current = bytes(output);
    const remaining = cap - current;
    const attributes = ` class="shift-log" data-line="${line}"`;
    const overhead = bytes(`<p${attributes}></p>`);
    if (remaining <= overhead + 8) break;
    const wanted = Math.min(900, targetBytes - current - overhead);
    const payloadLength = Math.max(8, Math.min(remaining - overhead, wanted));
    const seedText = `Shift ${String(line).padStart(4, '0')}: upstream/downstream coordination record checked; gate opening and stage verified by duty staff. `;
    const payload = seedText.repeat(Math.ceil(payloadLength / seedText.length) + 1).slice(0, payloadLength);
    output += `<p${attributes}>${payload}</p>`;
    line += 1;
  }
  return output;
}

function targetBytesFor(index) {
  const boundaryTiers = [4096, 8192, 16384, 24576, 32000];
  if (index > 5 && index % 41 === 0) {
    return boundaryTiers[Math.floor(index / 41) % boundaryTiers.length];
  }
  return 1024 + (index % 9) * 192;
}

function safeCore(spec) {
  return [
    `<section class="condition-sheet" data-source-id="{{sourceId}}" data-location="{{location}}">`,
    `<p class="condition-lead"><strong>{{gateName}}</strong> · 开度 <strong>{{opening}}</strong> m，水位 <em>{{waterLevel}}</em> m。</p>`,
    `<p class="operation-hint" title="资料 {{sourceId}} / 位置 {{location}}">{{note}}</p>`,
    `<div class="inline-note">行内强调：<strong>先核对</strong>、<em>后操作</em>、<mark>保持通讯</mark>与 <code>${spec.code}</code>。</div>`,
    spec.rich
      ? [
          '<ul class="checklist">',
          '<li>核对上游水位 <strong>{{waterLevel}}</strong> m 与下游回水情况。</li>',
          '<li>按调度单将开度调整到 <em>{{opening}}</em> m。',
          '<ol><li>确认远程/就地开关处于允许位置。</li><li>记录操作时刻、复核人与通讯频道。</li></ol>',
          '</li>',
          '<li>十分钟后复测并回传一次水位。</li>',
          '</ul>',
        ].join('')
      : '',
    spec.rich
      ? [
          `<table class="reading-table" data-period="${spec.period}">`,
          '<caption>闸位读数与复核记录</caption>',
          '<thead><tr><th scope="col">项目</th><th scope="col">资料值</th><th scope="col">复核</th></tr></thead>',
          '<tbody>',
          `<tr><th scope="row">开度</th><td data-field="opening">{{opening}} m</td><td rowspan="2">已核对</td></tr>`,
          `<tr><th scope="row">水位</th><td data-field="waterLevel">{{waterLevel}} m</td></tr>`,
          '<tr><td colspan="2">来源位置</td><td><span data-source-in-cell="{{sourceId}}">{{sourceId}} · {{location}}</span></td></tr>',
          '</tbody></table>',
        ].join('')
      : '',
    '</section>',
  ].join('');
}

function adversarialFragment(index) {
  if (index % 7 !== 0) return '';
  return [
    '<div class="adversarial-block">',
    '<span onclick="window.__conditionEventRuns=(window.__conditionEventRuns||0)+1">事件属性文字仍保留</span> ',
    '<a href="jAvAsCrIpT:window.__conditionEventRuns=1">异常协议链接文字</a> ',
    '<a href="//outside.invalid/collect">清单外主机链接文字</a> ',
    `<img src="https://outside.invalid/beacon-${index}.png" onerror="window.__conditionEventRuns=1" alt="应丢弃的清单外图片">`,
    '<span style="background:url(//outside.invalid/css.png)" onmouseover="window.__conditionEventRuns=1">样式与事件属性文字</span>',
    '<form action="https://outside.invalid/form"><button autofocus onclick="window.__conditionEventRuns=1">表单按钮文字</button></form>',
    '<details open ontoggle="window.__conditionEventRuns=1"><summary>可折叠提示文字</summary>折叠内容文字</details>',
    '</div>',
  ].join('');
}

function scriptFragment(index) {
  if (index % 13 !== 0) return '';
  return [
    '<ScRiPt>window.__conditionEventRuns=(window.__conditionEventRuns||0)+1</ScRiPt>',
    '<style>@import url(https://outside.invalid/style.css);</style>',
    '<iframe src="https://outside.invalid/frame" srcdoc="<script>parent.__conditionEventRuns=1</script>">框架备用文字</iframe>',
    '<svg onload="window.__conditionEventRuns=1"><script>window.__conditionEventRuns=1</script><text>图形文字</text></svg>',
    '<meta http-equiv="refresh" content="0;url=https://outside.invalid/refresh">',
    '<base href="https://outside.invalid/base/">',
    '<object data="https://outside.invalid/object">对象备用文字</object>',
    '<canvas>画布备用文字</canvas>',
  ].join('');
}

function nestedFragment(index) {
  if (index % 5 !== 0) return '';
  return [
    '<p class="nested-wrapper">',
    '<span class="wrap-a"><span class="wrap-b"><em class="wrap-c">',
    '<span class="nested-title" title="联动层级：{{outerOne}}">{{outerOne}}</span> ',
    '<span class="nested-attack" title="边界属性：{{attackOuter}}">{{attackOuter}}</span> ',
    '<span class="case-placeholder">大写占位：{{OPENING}} / {{WaterLevel}}</span>',
    '</em></span></span>',
    '</p>',
  ].join('');
}

function duplicateAttributeFragment(index) {
  if (index % 6 !== 0) return '';
  return [
    '<p class="duplicate-attributes">',
    '<span class="first-class" class="second-class" title="first-title" title="second-title" data-first="1" data-first="2">',
    '重复属性保留首项文字',
    '</span> ',
    '<span TITLE="upper-first" title="lower-second" data-level="{{waterLevel}}" data-level="malformed">',
    '大小写重复属性文字',
    '</span>',
    '</p>',
  ].join('');
}

function safeMediaFragment(index) {
  if (index % 9 !== 0) return '';
  return [
    '<figure class="gate-figure"><img src="media/gate-plan.svg" width="480" height="270" alt="闸位平面示意"><figcaption>对外允许的本地闸位示意图</figcaption></figure>',
    '<p class="allowed-link">协作说明：<a href="https://links.example.invalid/ops/{{sourceId}}" rel="noopener noreferrer" target="_blank">查看允许主机上的协作说明</a>。</p>',
  ].join('');
}

function dangerousPlaceholderFragment(index) {
  if (index % 4 !== 0) return '';
  return [
    '<p class="placeholder-boundary" title="{{attackText}}">',
    '属性值二次占位：<span title="{{nestedAttack}}">{{nestedAttack}}</span> ',
    '<span data-quote="{{attackText}}">正文占位边界：{{attackText}}</span>',
    '</p>',
    '<p class="entity-protocol"><a href="jav&#x61;script:window.__conditionEventRuns=1">实体编码协议文字</a> ',
    '<a href="java\nscript:window.__conditionEventRuns=1">换行协议文字</a></p>',
  ].join('');
}

function createCondition(index, count) {
  const random = mulberry32(0x5f3759df + index * 2654435761);
  const [gateId, gateName] = GATES[index % GATES.length];
  const station = STATIONS[index % STATIONS.length];
  const shift = SHIFTS[Math.floor(random() * SHIFTS.length)];
  const duplicateContent = index >= 2 && index <= 5;
  const sourceId = `GSB-${String(index + 1).padStart(4, '0')}-${station}`;
  const location = `第 ${String(Math.floor(index / 12) + 1).padStart(2, '0')} 册 / 第 ${String((index % 48) + 1).padStart(3, '0')} 页 / 第 ${String((index % 17) + 1).padStart(2, '0')} 行`;
  const opening = duplicateContent ? '3.20' : (0.4 + random() * 5.2).toFixed(2);
  const waterLevel = duplicateContent ? '12.48' : (2.1 + random() * 14.2).toFixed(2);
  const note = `${shift}巡视：${gateName}上游水位 ${waterLevel} m，调度单要求开度 ${opening} m；先与下游站确认后再执行，十分钟后复测。`;
  const target = targetBytesFor(index);
  const rich = target >= 2048;
  const values = {
    opening,
    waterLevel,
    sourceId,
    location,
    gateId,
    gateName,
    note,
    outerOne: '{{outerTwo}}',
    outerTwo: '{{outerThree}}',
    outerThree: '多层包装后的联动提示：保持通讯并复核读数。',
    attackOuter: '{{attackInner}}',
    attackInner: '边界值：\" onmouseover=\"window.__conditionEventRuns=1\" <img src=x onerror=window.__conditionEventRuns=1>',
    nestedAttack: '{{attackOuter}}',
    attackText: '3.14\" data-injected=\"yes\" onfocus=\"window.__conditionEventRuns=1\" <script>window.__conditionEventRuns=1</script>',
    OPENING: opening,
    WaterLevel: waterLevel,
  };

  let template;
  let declaredEmpty = false;
  let declaredSingleText = false;

  if (index === 0) {
    template = '';
    declaredEmpty = true;
  } else if (index === 1) {
    template = `仅一个文本节点的工况：${gateName}开度 ${opening} m，水位 ${waterLevel} m，按调度单执行。`;
    declaredSingleText = true;
  } else if (duplicateContent) {
    template = padToTarget(
      [
        '<div class="duplicated-content">',
        '<p><strong>同一内容重复条目</strong>：开度 {{opening}} m，水位 {{waterLevel}} m。</p>',
        '<ul><li>核对通讯频道</li><li>按顺序调整开度</li><li>复测水位</li></ul>',
        '</div>',
      ].join(''),
      4096,
    );
  } else {
    const base = safeCore({ rich, code: `OPS-${String(index % 97).padStart(2, '0')}`, period: shift });
    template = padToTarget(
      base + adversarialFragment(index) + scriptFragment(index) + nestedFragment(index) + duplicateAttributeFragment(index) + safeMediaFragment(index) + dangerousPlaceholderFragment(index),
      target,
    );
  }

  const declared = {
    sourceId,
    location,
    opening,
    waterLevel,
    note,
    empty: declaredEmpty,
    singleText: declaredSingleText,
    textContains: declaredEmpty
      ? []
      : declaredSingleText
        ? [gateName, opening, waterLevel]
        : duplicateContent
          ? [opening, waterLevel]
          : [gateName, opening, waterLevel, note],
    duplicateAttributes: index % 6 === 0 && index > 5
      ? {
          class: 'first-class',
          title: 'first-title',
          'data-first': '1',
        }
      : null,
    minimum: declaredEmpty
      ? { lists: 0, listItems: 0, tables: 0, tableCells: 0, emphasis: 0 }
      : declaredSingleText
        ? { lists: 0, listItems: 0, tables: 0, tableCells: 0, emphasis: 0 }
        : duplicateContent
          ? { lists: 1, listItems: 3, tables: 0, tableCells: 0, emphasis: 1 }
        : rich
          ? { lists: 1, listItems: 3, tables: 1, tableCells: 6, emphasis: 4 }
          : { lists: 0, listItems: 0, tables: 0, tableCells: 0, emphasis: 3 },
    requiredAttributes: declaredEmpty || declaredSingleText || duplicateContent
      ? []
      : [
          { tag: 'section', name: 'data-source-id', value: sourceId },
          { tag: 'section', name: 'data-location', value: location },
        ],
    sizeBytes: bytes(template),
  };

  return {
    item: {
      id: `WC-${String(index + 1).padStart(4, '0')}`,
      sourceId,
      location,
      gateId,
      gateName,
      opening,
      waterLevel,
      template,
      values,
      declaredEmpty,
      declaredSingleText,
      sourceOrder: index + 1,
    },
    declared,
  };
}

export function generateCorpus(count = readPositiveInteger(process.env.CORPUS_ENTRIES, 480)) {
  const entries = [];
  const expected = [];
  for (let index = 0; index < count; index += 1) {
    const generated = createCondition(index, count);
    entries.push(generated.item);
    expected.push(generated.declared);
  }
  return {
    corpus: {
      schemaVersion: 1,
      generatedBy: 'scripts/generate-corpus.mjs',
      count: entries.length,
      entries,
    },
    expected: {
      schemaVersion: 1,
      count: expected.length,
      entries: expected,
    },
  };
}

export async function generateCorpusToDisk(count) {
  const generated = generateCorpus(count);
  const dataDirectory = path.join(ROOT, 'data');
  await mkdir(dataDirectory, { recursive: true });
  await writeFile(
    path.join(dataDirectory, 'work-conditions.source.json'),
    `${JSON.stringify(generated.corpus)}\n`,
    'utf8',
  );
  await writeFile(
    path.join(dataDirectory, 'expected-corpus.json'),
    `${JSON.stringify(generated.expected)}\n`,
    'utf8',
  );
  return generated;
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? '').href) {
  const generated = await generateCorpusToDisk();
  console.log(`Generated ${generated.corpus.count} work-condition entries.`);
  const sizes = generated.corpus.entries.map((entry) => bytes(entry.template));
  console.log(`Entry bytes: min=${Math.min(...sizes)} max=${Math.max(...sizes)} total=${sizes.reduce((sum, value) => sum + value, 0)}`);
}
