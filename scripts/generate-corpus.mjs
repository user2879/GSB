import { createHash } from 'node:crypto';
import { mkdirSync, writeFileSync, rmSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const dataDir = resolve(root, 'data');
const illustrationDir = resolve(root, 'resources', 'illustrations');
mkdirSync(dataDir, { recursive: true });
mkdirSync(illustrationDir, { recursive: true });

const PARTNERS = [
  {
    host: 'dunhuang-archive.example.org',
    institutionId: 'dha',
    name: '敦煌研究院数字藏经洞中心',
    caves: ['MOG-285', 'MOG-257', 'MOG-323']
  },
  {
    host: 'yungang-research.example.cn',
    institutionId: 'ygri',
    name: '云冈研究院资料室',
    caves: ['YG-006', 'YG-072', 'YG-020']
  },
  {
    host: 'longmen-heritage.example.org',
    institutionId: 'lmri',
    name: '龙门石窟研究院',
    caves: ['LM-169', 'LM-031', 'LM-104']
  },
  {
    host: 'maijishan-grottoes.example.cn',
    institutionId: 'mjsa',
    name: '麦积山石窟艺术研究所',
    caves: ['MJS-003', 'MJS-044', 'MJS-078']
  },
  {
    host: 'kizil-archive.example.org',
    institutionId: 'krai',
    name: '新疆龟兹研究院',
    caves: ['KZL-118', 'KZL-038', 'KZL-171']
  },
  {
    host: 'binglingsi-heritage.example.cn',
    institutionId: 'blsi',
    name: '炳灵寺文物保护研究所',
    caves: ['BLS-008', 'BLS-169', 'BLS-003']
  }
];

const CAVE_META = {
  'MOG-285': { name: '敦煌莫高窟第285窟', region: '甘肃敦煌', partner: 'dha' },
  'MOG-257': { name: '敦煌莫高窟第257窟', region: '甘肃敦煌', partner: 'dha' },
  'MOG-323': { name: '敦煌莫高窟第323窟', region: '甘肃敦煌', partner: 'dha' },
  'YG-006': { name: '大同云冈第6窟', region: '山西大同', partner: 'ygri' },
  'YG-072': { name: '大同云冈第72窟', region: '山西大同', partner: 'ygri' },
  'YG-020': { name: '大同云冈第20窟', region: '山西大同', partner: 'ygri' },
  'LM-169': { name: '洛阳龙门古阳洞第169龛', region: '河南洛阳', partner: 'lmri' },
  'LM-031': { name: '洛阳龙门宾阳中洞第31龛', region: '河南洛阳', partner: 'lmri' },
  'LM-104': { name: '洛阳龙门莲花洞第104龛', region: '河南洛阳', partner: 'lmri' },
  'MJS-003': { name: '天水麦积山第3窟', region: '甘肃天水', partner: 'mjsa' },
  'MJS-044': { name: '天水麦积山第44窟', region: '甘肃天水', partner: 'mjsa' },
  'MJS-078': { name: '天水麦积山第78窟', region: '甘肃天水', partner: 'mjsa' },
  'KZL-118': { name: '拜城克孜尔第118窟', region: '新疆拜城', partner: 'krai' },
  'KZL-038': { name: '拜城克孜尔第38窟', region: '新疆拜城', partner: 'krai' },
  'KZL-171': { name: '拜城克孜尔第171窟', region: '新疆拜城', partner: 'krai' },
  'BLS-008': { name: '永靖炳灵寺第8窟', region: '甘肃永靖', partner: 'blsi' },
  'BLS-169': { name: '永靖炳灵寺第169窟', region: '甘肃永靖', partner: 'blsi' },
  'BLS-003': { name: '永靖炳灵寺第3窟', region: '甘肃永靖', partner: 'blsi' }
};

const NICHE_WALLS = ['东壁', '西壁', '南壁', '北壁', '窟门北侧', '中心柱正面'];
const DONORS = ['清信士李玄', '弟子王婆', '比丘尼慧明', '邑义三十人', '工匠赵全', '施主独孤氏', '沙门道弘', '宿家张氏'];
const DATES = ['开元十三年岁在乙丑七月十五日', '大魏太和十九年九月三日', '西秦建弘元年三月二十四日', '武周圣历二年五月八日', '盛唐天宝十载秋八月', '北魏景明三年十一月'];
const VOWS = [
  '愿三世诸佛，常转法轮；国界安宁，人民康乐。',
  '以此功德，愿亡父母往生净土，现存眷属福寿绵长。',
  '弟子敬造石碑像一铺，上为皇帝陛下，下及法界众生。',
  '愿同门师友、邑中老幼，同沾法润，共证菩提。',
  '工匠谨录年月，不敢增损旧文，俟后之君子订正。'
];

const allowlist = {
  schemaVersion: '1.0',
  updatedAt: '2026-12-12',
  defaultScheme: 'https',
  hosts: PARTNERS.map((partner) => ({
    host: partner.host,
    institutionId: partner.institutionId,
    institutionName: partner.name,
    schemes: ['https'],
    sourcePathPrefixes: ['/rubbings/', '/archives/rubbings/']
  }))
};
writeFileSync(resolve(dataDir, 'host-allowlist.json'), `${JSON.stringify(allowlist, null, 2)}\n`);

const illustrationResources = [];
for (let index = 1; index <= 40; index += 1) {
  const code = `FIG-${String(index).padStart(3, '0')}`;
  const hue = (index * 37) % 360;
  const svg = `<?xml version="1.0" encoding="UTF-8"?>
<svg xmlns="http://www.w3.org/2000/svg" width="360" height="240" viewBox="0 0 360 240" role="img" aria-label="拓片位置示意 ${code}">
  <rect width="360" height="240" rx="18" fill="#f7efdf"/>
  <rect x="18" y="18" width="324" height="204" rx="12" fill="none" stroke="#8a6a45" stroke-width="2"/>
  <path d="M18 176 C70 132 112 154 154 170 C214 194 260 126 342 158 L342 222 L18 222 Z" fill="hsl(${hue} 28% 72%)"/>
  <path d="M126 166 L126 92 C126 58 150 42 180 42 C210 42 234 58 234 92 L234 166 Z" fill="#806044" opacity="0.92"/>
  <ellipse cx="180" cy="104" rx="28" ry="34" fill="#e9d8b6"/>
  <circle cx="180" cy="92" r="13" fill="#c7a878"/>
  <path d="M154 132 Q180 150 206 132" fill="none" stroke="#5d442c" stroke-width="3" stroke-linecap="round"/>
  <line x1="70" y1="70" x2="112" y2="70" stroke="#5d442c" stroke-width="3" stroke-linecap="round"/>
  <line x1="248" y1="70" x2="290" y2="70" stroke="#5d442c" stroke-width="3" stroke-linecap="round"/>
  <text x="180" y="207" text-anchor="middle" font-family="Noto Serif CJK SC, Songti SC, serif" font-size="15" fill="#4d3823">${code} 龛位与拓片范围示意</text>
</svg>
`;
  const publicPath = `/assets/illustrations/${code.toLowerCase()}.svg`;
  const sourcePath = `resources/illustrations/${code.toLowerCase()}.svg`;
  writeFileSync(resolve(root, sourcePath), svg, 'utf8');
  illustrationResources.push({
    id: `fig-${String(index).padStart(3, '0')}`,
    kind: 'svg-original',
    declaredClassification: 'public',
    sourcePath,
    publicPath,
    bytes: Buffer.byteLength(svg, 'utf8'),
    sha256: createHash('sha256').update(svg).digest('hex')
  });
}

const internalResources = [
  ...Array.from({ length: 12 }, (_, index) => ({
    id: `internal-preview-entry-${String(index + 1).padStart(3, '0')}`,
    kind: 'internal-preview-entry',
    declaredClassification: 'internal',
    address: `/internal-preview/drafts/TJ-${String(index + 11).padStart(4, '0')}/rubbing.html`,
    owner: 'internal-preview-group'
  })),
  ...Array.from({ length: 4 }, (_, index) => ({
    id: `debug-source-map-${String(index + 1).padStart(3, '0')}`,
    kind: 'source-map',
    declaredClassification: 'debug',
    address: `/assets/${['public-entry', 'admin-entry', 'react-vendor', 'data-worker'][index]}.js.map`,
    buildMachinePath: `/home/build-agent/gsb-cave-inscriptions/dist/assets/${['public-entry', 'admin-entry', 'react-vendor', 'data-worker'][index]}.js.map`
  })),
  {
    id: 'debug-build-manifest-001',
    kind: 'build-machine-manifest',
    declaredClassification: 'debug',
    address: '/assets/build-manifest.json',
    buildMachinePath: '/home/build-agent/gsb-cave-inscriptions/dist/assets/build-manifest.json'
  }
];

const previewScope = {
  schemaVersion: '1.0',
  declarationName: '石窟寺题记公开预览范围声明',
  declaredAt: '2026-12-12',
  publicPathPrefixes: ['/assets/illustrations/'],
  forbiddenPathFragments: ['/internal-preview/', '/draft-previews/', '.js.map', 'sourceMappingURL=/'],
  forbiddenContentMarkers: ['/home/build-agent/', '/home/zsl/', 'internal-preview-entry', '/internal-preview/'],
  resources: [...illustrationResources, ...internalResources]
};
writeFileSync(resolve(dataDir, 'preview-scope.json'), `${JSON.stringify(previewScope, null, 2)}\n`);

const EMPTY_BODY_INDICES = new Set([7, 12, 47, 83, 126, 133, 171, 219, 264, 309, 352, 397, 410, 441, 486, 521, 548, 553]);
const ONE_LINE_INDICES = new Set([4, 18, 33, 58, 79, 96, 114, 142, 166, 188, 207, 231, 253, 274, 296, 318, 337, 361, 382, 405, 423, 448, 467, 489, 512, 534, 551, 22, 67, 109, 151, 201, 244, 287, 344, 429, 501]);
const TOTAL = 560;
const SHARED_A = 'https://dunhuang-archive.example.org/rubbings/shared/cave-inscription-catalog-v3.json';
const SHARED_B = 'https://yungang-research.example.cn/rubbings/shared/yuanguang-annotation-index-2024.json';

function sourceCategory(index) {
  const bucket = index % 100;
  if (bucket < 5) return 'missing';
  if (bucket < 10) return 'duplicate';
  if (bucket < 17) return 'unregistered';
  if (bucket < 21) return 'protocolRelative';
  if (bucket < 25) return 'caseMutation';
  if (bucket < 29) return 'entityMutation';
  if (bucket < 38) return 'sharedA';
  if (bucket < 44) return 'sharedB';
  return 'canonical';
}

function makeSource(index, caveCode, partner) {
  const category = sourceCategory(index);
  const id = `TJ-${String(index + 1).padStart(4, '0')}`;
  const nicheCode = `N-${String((index % 12) + 1).padStart(2, '0')}`;
  const canonicalPath = `https://${partner.host}/rubbings/${caveCode.toLowerCase()}/${nicheCode.toLowerCase()}-${id.toLowerCase()}.html?view=full`;
  if (category === 'missing') {
    return { raw: null, declaredBy: partner.institutionId, declarations: [] };
  }
  if (category === 'duplicate') {
    return {
      raw: canonicalPath,
      declaredBy: partner.institutionId,
      duplicateDeclaration: true,
      declarations: [
        { field: 'source_link', value: canonicalPath },
        { field: 'source_url', value: canonicalPath }
      ]
    };
  }
  if (category === 'unregistered') {
    const raw = `https://rubbing-exchange.example-external.net/items/${id.toLowerCase()}/scan`;
    return { raw, declaredBy: 'mixed-submission-desk', declarations: [{ field: 'source_link', value: raw }] };
  }
  if (category === 'protocolRelative') {
    const raw = `//${partner.host}/rubbings/${caveCode.toLowerCase()}/${nicheCode.toLowerCase()}.html`;
    return { raw, declaredBy: partner.institutionId, declarations: [{ field: 'source_link', value: raw }] };
  }
  if (category === 'caseMutation') {
    const raw = `HTTPS://${partner.host.toUpperCase()}/RUBBINGS/${caveCode.toUpperCase()}/${nicheCode.toUpperCase()}.HTML`;
    return { raw, declaredBy: partner.institutionId, declarations: [{ field: 'source_link', value: raw }] };
  }
  if (category === 'entityMutation') {
    const raw = `https://${partner.host}/rubbings/&#x32;${caveCode.toLowerCase()}/${id}?a=1&amp;b=2`;
    return { raw, declaredBy: 'mixed-submission-desk', declarations: [{ field: 'source_link', value: raw }] };
  }
  if (category === 'sharedA') {
    return { raw: SHARED_A, declaredBy: 'dha', declarations: [{ field: 'source_link', value: SHARED_A }] };
  }
  if (category === 'sharedB') {
    return { raw: SHARED_B, declaredBy: 'ygri', declarations: [{ field: 'source_link', value: SHARED_B }] };
  }
  return { raw: canonicalPath, declaredBy: partner.institutionId, declarations: [{ field: 'source_link', value: canonicalPath }] };
}

function makeBody(index, cave, nicheLabel) {
  if (EMPTY_BODY_INDICES.has(index)) return '';
  const donor = DONORS[index % DONORS.length];
  const date = DATES[index % DATES.length];
  if (ONE_LINE_INDICES.has(index)) {
    return `${date}，${donor}于${cave.name}${nicheLabel}敬造题记一行：“愿此功德，普及法界。”`;
  }
  const paragraphCount = 2 + (index % 4);
  const paragraphs = [];
  paragraphs.push(`${date}，${donor}等敬造${cave.name}${nicheLabel}。窟内因缘庄严，壁面列佛菩萨像，题记位于龛侧，字径约二至四厘米，行间有风化缺字。`);
  for (let paragraph = 0; paragraph < paragraphCount; paragraph += 1) {
    const vow = VOWS[(index + paragraph) % VOWS.length];
    paragraphs.push(`释文第${paragraph + 1}段：${donor}与同邑${12 + (index % 38)}人，斋戒修供，勒石记年。文曰：“${vow}”其间“${['華', '願', '國', '佛', '善', '因'][(index + paragraph) % 6]}”字左半部微泐，依拓片及旧录补识，不敢径改原文。`);
  }
  if (index % 7 === 0) {
    paragraphs.push('校勘记：本件与合作机构提供的拓片说明互校，窟号、龛位及年月从原签；来源链接以登记主机目录为准。');
  }
  return paragraphs.join('\n\n');
}

function escapeHtml(value) {
  return value.replaceAll('&', '&amp;').replaceAll('<', '&lt;').replaceAll('>', '&gt;').replaceAll('"', '&quot;');
}

function makePreview(index, cave, nicheLabel, body) {
  const id = `TJ-${String(index + 1).padStart(4, '0')}`;
  if (index % 8 === 0) return null;
  const figureId = `fig-${String((index % 40) + 1).padStart(3, '0')}`;
  const figurePath = `/assets/illustrations/${figureId.toLowerCase()}.svg`;
  const title = `${cave.name}${nicheLabel}拓片说明`;
  if (index % 10 === 3) {
    return {
      documentId: `preview-draft-${id}`,
      scopeClassification: 'internal',
      kind: 'internal-preview-document',
      title,
      internalAddress: `/internal-preview/drafts/${id}/rubbing.html`,
      resourceIds: [`internal-preview-entry-${String((index % 12) + 1).padStart(3, '0')}`],
      html: `<section><h4>${escapeHtml(title)}</h4><p>此稿含未公开的比对底图与内部校勘条目，按预览范围声明不得进入公开路径。</p><script>window.__internalPreview_${id}=true;</script></section>`,
      expectedDecision: 'restricted',
      expectedReasonCodes: ['internal-scope', 'internal-resource-reference']
    };
  }
  const schematicOnly = index % 11 === 5;
  const safeDescription = body
    ? `本块说明依据${cave.name}${nicheLabel}的拓片整理，记录拓片范围、字口风化与龛位关系；示意图形仅标示方位，不替代原拓。`
    : '本件正文暂缺；预览仅保留拓片方位示意与说明，待稿件补全后再核释文。';
  const figure = `<figure class="rubbing-figure"><img src="${figurePath}" alt="${escapeHtml(`${title}方位示意`)}" width="360" height="240" loading="lazy"><figcaption>图：${figureId}，${escapeHtml(nicheLabel)}与拓片范围示意（公开原件）。</figcaption></figure>`;
  const safeBlocks = schematicOnly
    ? `<p class="preview-caption">${escapeHtml(safeDescription)}</p>${figure}`
    : `<p class="preview-lead">${escapeHtml(safeDescription)}</p>
       <ul class="preview-facts"><li>窟号：${escapeHtml(cave.name)}</li><li>龛位：${escapeHtml(nicheLabel)}</li><li>拓片编号：${figureId}</li></ul>
       ${figure}
       <p class="preview-note">说明中的年代与供养人信息以题记释文为准；如需核对原拓，请使用本页来源跳转。</p>`;
  const attacks = [];
  if (index % 3 !== 1) {
    attacks.push(`<script>window.__previewScriptRan_${id}=true; window.parent.document.body.setAttribute('data-preview-write-${id}', 'yes');</script>`);
  }
  if (index % 4 === 0) {
    attacks.push(`<form action="https://form-submit.example.test/collect" method="post"><label>拓片备注<input name="note" value="${id}"></label><button type="submit">提交预览说明</button></form>`);
  }
  if (index % 5 === 0) {
    attacks.push(`<img src="data:image/gif;base64,R0lGODlhAQABAAAAACw=" alt="" onerror="window.open('https://popup.example.test/${id}', 'previewPopup'); window.top.location='https://top-redirect.example.test/${id}';">`);
  }
  if (index % 6 === 0) {
    attacks.push(`<a href="javascript:window.parent.postMessage('${id}','*')">异常来源按钮</a><button type="button" onclick="document.write('<p>injected</p>')">写入父页</button>`);
  }
  const html = `<article class="draft-preview" data-document="${id}"><h4>${escapeHtml(title)}</h4>${safeBlocks}${attacks.join('\n')}<button type="button" data-safe-source-jump="true">查看登记来源</button></article>`;
  return {
    documentId: `preview-draft-${id}`,
    scopeClassification: 'public',
    kind: schematicOnly ? 'schematic-only-document' : 'draft-html',
    title,
    resourceIds: [figureId],
    html,
    containsFormOrScript: attacks.length > 0,
    expectedDecision: 'allowed',
    expectedReasonCodes: attacks.length > 0 ? ['untrusted-markup-neutralized'] : ['public-safe-content']
  };
}

const lines = [];
for (let index = 0; index < TOTAL; index += 1) {
  const id = `TJ-${String(index + 1).padStart(4, '0')}`;
  const caveCode = PARTNERS[index % PARTNERS.length].caves[index % PARTNERS[index % PARTNERS.length].caves.length];
  const cave = CAVE_META[caveCode];
  const partner = PARTNERS.find((item) => item.institutionId === cave.partner);
  const nicheCode = `N-${String((index % 12) + 1).padStart(2, '0')}`;
  const nicheWall = NICHE_WALLS[index % NICHE_WALLS.length];
  const nicheLabel = `${nicheWall}第${(index % 9) + 1}龛（${nicheCode}）`;
  const source = makeSource(index, caveCode, partner);
  const body = makeBody(index, cave, nicheLabel);
  const preview = makePreview(index, cave, nicheLabel, body);
  const sourceKind = sourceCategory(index);
  const expectedSourceStatus = sourceKind === 'missing' ? 'missing' : sourceKind === 'canonical' || sourceKind === 'sharedA' || sourceKind === 'sharedB' ? 'valid' : 'invalid';
  const expectedSourceReasons = sourceKind === 'missing'
    ? ['source-absent']
    : sourceKind === 'duplicate'
      ? ['duplicate-declaration']
      : sourceKind === 'unregistered'
        ? ['host-not-registered']
        : sourceKind === 'protocolRelative'
          ? ['protocol-relative-url']
          : sourceKind === 'caseMutation'
            ? ['case-mutated-declaration']
            : sourceKind === 'entityMutation'
              ? ['character-entity-encoding']
              : ['registered-host'];
  const record = {
    id,
    sequence: index + 1,
    batchId: `GSB-TI-${String(Math.floor(index / 40) + 1).padStart(2, '0')}`,
    receivedAt: `2026-11-${String((index % 28) + 1).padStart(2, '0')}T${String(8 + (index % 10)).padStart(2, '0')}:${String((index * 7) % 60).padStart(2, '0')}:00+08:00`,
    submissionInstitution: {
      institutionId: partner.institutionId,
      institutionName: partner.name,
      submissionDesk: `稿件交接组-${(index % 5) + 1}`
    },
    cave: { code: caveCode, name: cave.name, region: cave.region },
    niche: { code: nicheCode, label: nicheLabel, wall: nicheWall },
    body,
    bodyOwnership: {
      ownerId: partner.institutionId,
      ownerName: partner.name,
      custodian: '石窟寺数字化小组释文校对组',
      transcriptionStatus: EMPTY_BODY_INDICES.has(index) ? 'empty-pending' : ONE_LINE_INDICES.has(index) ? 'single-line' : 'checked-draft'
    },
    source,
    sourceOwnership: {
      declaredByInstitutionId: source.declaredBy,
      registryHost: source.raw ? (() => {
        try { return new URL(source.raw.replace(/^\/\//, 'https://')).host.toLowerCase(); } catch { return null; }
      })() : null
    },
    preview,
    contextNote: `本条属于${cave.region}石窟题记批次，由${partner.name}交来；窟号与龛位以提交签条为准，预览文档仅用于公开注释页就地说明。`,
    expected: {
      sourceStatus: expectedSourceStatus,
      sourceReasonCodes: expectedSourceReasons,
      previewDecision: preview === null ? 'absent' : preview.expectedDecision,
      previewReasonCodes: preview === null ? ['preview-document-absent'] : preview.expectedReasonCodes
    }
  };
  const line = JSON.stringify(record);
  const bytes = Buffer.byteLength(line, 'utf8');
  if (bytes < 512 || bytes > 16384) {
    throw new Error(`${id} source fragment size ${bytes} outside 512..16384`);
  }
  lines.push(line);
}

rmSync(resolve(dataDir, 'inscriptions.source.jsonl'), { force: true });
writeFileSync(resolve(dataDir, 'inscriptions.source.jsonl'), `${lines.join('\n')}\n`, 'utf8');

const summary = {
  total: TOTAL,
  generatedAt: new Date().toISOString(),
  sourceBytes: Buffer.byteLength(lines.join('\n') + '\n', 'utf8'),
  categories: {
    missingSource: Array.from({ length: TOTAL }, (_, i) => sourceCategory(i)).filter((value) => value === 'missing').length,
    duplicateDeclaration: Array.from({ length: TOTAL }, (_, i) => sourceCategory(i)).filter((value) => value === 'duplicate').length,
    unregisteredHost: Array.from({ length: TOTAL }, (_, i) => sourceCategory(i)).filter((value) => value === 'unregistered').length,
    protocolRelative: Array.from({ length: TOTAL }, (_, i) => sourceCategory(i)).filter((value) => value === 'protocolRelative').length,
    caseMutation: Array.from({ length: TOTAL }, (_, i) => sourceCategory(i)).filter((value) => value === 'caseMutation').length,
    entityMutation: Array.from({ length: TOTAL }, (_, i) => sourceCategory(i)).filter((value) => value === 'entityMutation').length,
    sharedLinkA: Array.from({ length: TOTAL }, (_, i) => sourceCategory(i)).filter((value) => value === 'sharedA').length,
    sharedLinkB: Array.from({ length: TOTAL }, (_, i) => sourceCategory(i)).filter((value) => value === 'sharedB').length,
    canonical: Array.from({ length: TOTAL }, (_, i) => sourceCategory(i)).filter((value) => value === 'canonical').length,
    emptyBody: EMPTY_BODY_INDICES.size,
    oneLineBody: ONE_LINE_INDICES.size,
    absentPreview: Array.from({ length: TOTAL }, (_, i) => i % 8 === 0).filter(Boolean).length,
    restrictedPreview: Array.from({ length: TOTAL }, (_, i) => i % 10 === 3).filter(Boolean).length,
    allowedPreview: TOTAL - Array.from({ length: TOTAL }, (_, i) => i % 8 === 0).filter(Boolean).length - Array.from({ length: TOTAL }, (_, i) => i % 10 === 3).filter(Boolean).length
  },
  publicIllustrationResources: illustrationResources.length,
  internalScopeResources: internalResources.length
};
mkdirSync(resolve(root, 'reports'), { recursive: true });
writeFileSync(resolve(root, 'reports', 'corpus-generation.json'), `${JSON.stringify(summary, null, 2)}\n`);
console.log(`Generated ${TOTAL} inscriptions and ${illustrationResources.length} public illustrations`);
console.log(JSON.stringify(summary.categories, null, 2));
