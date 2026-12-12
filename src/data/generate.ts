import { mkdirSync, writeFileSync } from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import type {
  Activity, Dataset, IllustrationManifest, RawFragment, ReleaseScope,
} from '../shared/types';

const ROOT = join(dirname(fileURLToPath(import.meta.url)), '..', '..');
const OUT_DIR = join(ROOT, 'data', 'datasets');

const PUBLIC_HOSTS = ['images.volunteer-cdn.example', 'assets.gongyi-media.example'];
const INTERNAL_HOSTS = ['intranet.volunteer.internal', '192.168.10.20'];
const ILLEGAL_HOSTS = ['pic.random-host.example', 'photo.thirdparty-upload.example'];

const ACTIVITY_NAMES = [
  '社区助老陪伴', '河岸净滩行动', '乡村支教课堂', '应急救护培训', '山区图书漂流',
  '城市导览志愿', '流浪动物照护', '环保市集筹备', '手语翻译服务', '临终关怀探访',
  '赛事保障支援', '春运暖心驿站', '植树造林行动', '非遗文化推广', '献血宣传动员',
];

const SCOPE: ReleaseScope = {
  publicHosts: PUBLIC_HOSTS,
  internalHosts: INTERNAL_HOSTS,
  prepSectionMarker: 'PREP-SECTION',
};

function mulberry32(seed: number) {
  let a = seed >>> 0;
  return () => {
    a |= 0;
    a = (a + 0x6d2b79f5) | 0;
    let t = Math.imul(a ^ (a >>> 15), 1 | a);
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

function pick<T>(rnd: () => number, arr: T[]): T {
  return arr[Math.floor(rnd() * arr.length)];
}

function int(rnd: () => number, min: number, max: number): number {
  return min + Math.floor(rnd() * (max - min + 1));
}

function buildManifest(rnd: () => number, count: number): IllustrationManifest {
  const illustrations = [];
  for (let i = 0; i < Math.max(40, Math.floor(count * 0.35)); i++) {
    const roll = rnd();
    let sourceHost: string;
    let allowed: boolean;
    if (roll < 0.62) {
      sourceHost = pick(rnd, PUBLIC_HOSTS);
      allowed = true;
    } else if (roll < 0.82) {
      sourceHost = pick(rnd, ILLEGAL_HOSTS);
      allowed = false;
    } else {
      sourceHost = pick(rnd, INTERNAL_HOSTS);
      allowed = false;
    }
    illustrations.push({ file: `illus-${String(i).padStart(4, '0')}.svg`, sourceHost, allowed });
  }
  return { publicHosts: PUBLIC_HOSTS, internalHosts: INTERNAL_HOSTS, illustrations };
}

function svgBadge(rnd: () => number, broken: boolean): string {
  const prefix = rnd() < 0.5 ? 'svg:' : 's:';
  const xmlns = rnd() < 0.5
    ? 'xmlns:svg="http://www.w3.org/2000/svg"'
    : 'xmlns:s="http://www.w3.org/2000/svg"';
  const p = prefix;
  const fill = pick(rnd, ['#2f7d4f', '#1d5fa7', '#b85c00', '#7a3e9d']);
  const shapes = [
    `<${p}circle cx="32" cy="32" r="22" fill="${fill}"/>`,
    `<${p}rect x="10" y="10" width="44" height="44" rx="8" fill="${fill}"/>`,
    `<${p}path d="M32 8 L56 52 H8 Z" fill="${fill}"/>`,
  ];
  const shape = pick(rnd, shapes);
  const close = broken ? '' : `</${p}svg>`;
  return `<${p}svg ${xmlns} width="64" height="64" viewBox="0 0 64 64" role="img">` +
    `${shape}<${p}text x="32" y="38" text-anchor="middle" fill="#fff" font-size="12">志愿</${p}text>${close}`;
}

function mathFormula(rnd: () => number, broken: boolean): string {
  const prefix = rnd() < 0.5 ? 'm:' : 'math:';
  const xmlns = rnd() < 0.5
    ? 'xmlns:m="http://www.w3.org/1998/Math/MathML"'
    : 'xmlns:math="http://www.w3.org/1998/Math/MathML"';
  const p = prefix;
  const body = [
    `<${p}mfrac><${p}mrow><${p}mn>1</${p}mn><${p}mo>+</${p}mo><${p}mn>2</${p}mn></${p}mrow><${p}mn>3</${p}mn></${p}mfrac>`,
    `<${p}msup><${p}mi>x</${p}mi><${p}mn>2</${p}mn></${p}msup><${p}mo>+</${p}mo><${p}msub><${p}mi>y</${p}mi><${p}mi>n</${p}mi></${p}msub>`,
    `<${p}msqrt><${p}mrow><${p}msup><${p}mi>a</${p}mi><${p}mn>2</${p}mn></${p}msup><${p}mo>+</${p}mo><${p}msup><${p}mi>b</${p}mi><${p}mn>2</${p}mn></${p}msup></${p}mrow></${p}msqrt>`,
    `<${p}munderover><${p}mo>∑</${p}mo><${p}mrow><${p}mi>i</${p}mi><${p}mo>=</${p}mo><${p}mn>1</${p}mn></${p}mrow><${p}mi>n</${p}mi></${p}munderover><${p}msub><${p}mi>x</${p}mi><${p}mi>i</${p}mi></${p}msub>`,
  ];
  const close = broken ? '' : `</${p}math>`;
  return `<${p}math ${xmlns} display="block">${pick(rnd, body)}${close}`;
}

function brokenEntities(rnd: () => number): string {
  const variants = [
    '筹备组提醒：名额有限（剩余 3&nbsp 个），报名从速。',
    '满意度 &gt 95% 的领队将获得纪念徽章 &copy 2026。',
    '预算公式 A&#61 B，单价 &#165;20，合计 &#8364 120。',
    '注意事项：年龄 ≥18 岁，时长 &asymp 4 小时。',
    '集合时间 08:30 &amp 天气 &lt 30℃ 时照常开展。',
  ];
  return pick(rnd, variants);
}

function deformedAttributes(rnd: () => number): string {
  const variants = [
    '<a href|="https://volunteer-cn.example/signup">报名入口</a>',
    '<img src|="https://images.volunteer-cdn.example/illus-0001.svg" alt|"活动插画" width="240" height="160">',
    '<span class "tag" title|"热门项目">推荐</span>',
    '<a href = "https://volunteer-cn.example/detail" class|"link">详情页</a>',
  ];
  return pick(rnd, variants);
}

function illustrationRef(rnd: () => number, manifest: IllustrationManifest): string {
  const entry = pick(rnd, manifest.illustrations);
  const url = `https://${entry.sourceHost}/assets/${entry.file}`;
  const attrStyle = rnd() < 0.4 ? 'src|=' : 'src=';
  return `<figure class="illustration"><img ${attrStyle}"${url}" alt="插画 ${entry.file}" width="320" height="200" loading="lazy"><figcaption>来源：${entry.sourceHost}</figcaption></figure>`;
}

function unclosedStructure(rnd: () => number): string {
  const variants = [
    '<div class="notice"><p>本活动需提前 30 分钟签到。',
    '<ul><li>携带身份证件<li>穿着舒适鞋子<li>服从领队安排',
    '<blockquote><p>志愿者誓词节选：尽己所能，不计报酬。',
    '<section><h3>物资清单</h3><p>手套、水壶、急救包',
  ];
  return pick(rnd, variants);
}

function paragraph(rnd: () => number): string {
  const texts = [
    '{{活动名称}}本周六在市民中心集合，志愿者将分三组开展服务，全程约四小时。',
    '领队已确认物资与场地，{{活动名称}}参与人员请于前一日完成线上安全培训。',
    '{{活动名称}}面向全体注册志愿者开放，累计服务时长可计入年度公益档案。',
    '协作单位为本次{{活动名称}}提供饮水与遮阳棚，现场设医疗保障点。',
    '请参与{{活动名称}}的志愿者佩戴统一袖标，结束后按分组交还借用物资。',
  ];
  return `<p>${pick(rnd, texts)}</p>`;
}

const FILLER_POOL = [
  '<p>补充说明：服务过程中请注意防暑降温，留意同行志愿者与服务对象的身体状况。</p>',
  '<p>活动记录将在结束后两个工作日内归档，可在个人中心查询服务时长与评价。</p>',
  '<p>如遇极端天气或突发情况，领队将通过群公告提前通知调整或顺延安排。</p>',
];

function padToSize(html: string, rnd: () => number, targetKiB: number): string {
  const target = targetKiB * 1024;
  if (html.length >= target) return html;
  let out = html;
  while (out.length < target) {
    out += pick(rnd, FILLER_POOL);
  }
  return out;
}

function enforceSizeRange(html: string, rnd: () => number): string {
  const MIN = 520;
  const MAX = 14 * 1024;
  let out = html;
  while (Buffer.byteLength(out, 'utf8') < MIN) {
    out += pick(rnd, FILLER_POOL);
  }
  while (Buffer.byteLength(out, 'utf8') > MAX) {
    const last = out.lastIndexOf('<p>');
    if (last <= 0) break;
    out = out.slice(0, last);
  }
  while (Buffer.byteLength(out, 'utf8') < MIN) {
    out += pick(rnd, FILLER_POOL);
  }
  return out;
}

function makeFragment(rnd: () => number, index: number, activity: Activity, manifest: IllustrationManifest): RawFragment {
  const id = `F0001`.replace('0001', String(index + 1).padStart(4, '0'));
  const roll = rnd();
  let html: string;
  const big = rnd() < 0.06;
  if (roll < 0.24) {
    html = `${paragraph(rnd)}${svgBadge(rnd, rnd() < 0.008)}${paragraph(rnd)}`;
  } else if (roll < 0.46) {
    html = `${paragraph(rnd)}${mathFormula(rnd, rnd() < 0.008)}${paragraph(rnd)}`;
  } else if (roll < 0.58) {
    html = `${paragraph(rnd)}${brokenEntities(rnd)}${paragraph(rnd)}`;
  } else if (roll < 0.68) {
    html = `${paragraph(rnd)}${deformedAttributes(rnd)}${paragraph(rnd)}`;
  } else if (roll < 0.86) {
    html = `${paragraph(rnd)}${illustrationRef(rnd, manifest)}${paragraph(rnd)}`;
  } else if (roll < 0.93) {
    html = `${paragraph(rnd)}${unclosedStructure(rnd)}`;
  } else if (roll < 0.97) {
    const unknown = rnd() < 0.5
      ? '<v:badge xmlns:v="https://vendor.example/ns/v2">联盟合作</v:badge>'
      : '<w:formula xmlns:w="https://wordml.example/math">x+yy</w:formula>';
    html = `${paragraph(rnd)}${unknown}${paragraph(rnd)}`;
  } else {
    html = `${paragraph(rnd)}<p>报名状态：<img src|="https://${pick(rnd, INTERNAL_HOSTS)}/secret/plan-${int(rnd, 1, 9)}.png" alt="内部图" width="200" height="120"></p>`;
  }
  const prep = rnd() < 0.07;
  if (prep) {
    html = `<!-- PREP-SECTION:${activity.id} -->` +
      '<div class="prep"><h3>筹备中：招募方案与预算口径（未定稿）</h3>' +
      `<p>预算测算：人均物料 ¥${int(rnd, 20, 90)}，拟招募 ${int(rnd, 30, 120)} 人，待理事会确认。</p></div>` +
      html;
  }
  if (big) html = padToSize(html, rnd, 14);
  else if (rnd() < 0.3) html = padToSize(html, rnd, int(rnd, 1, 4));
  html = enforceSizeRange(html, rnd);
  return { id, activityId: activity.id, index, html, prep };
}

function generate(scale: number, seed: number): Dataset {
  const rnd = mulberry32(seed);
  const activities: Activity[] = ACTIVITY_NAMES
    .slice(0, Math.min(ACTIVITY_NAMES.length, Math.max(6, Math.ceil(scale / 45))))
    .map((name, i) => ({ id: `A${String(i + 1).padStart(2, '0')}`, name }));
  const manifest = buildManifest(rnd, scale);
  const fragments: RawFragment[] = [];
  for (let i = 0; i < scale; i++) {
    const activity = activities[i % activities.length];
    fragments.push(makeFragment(rnd, i, activity, manifest));
  }
  return {
    generatedAt: new Date(0).toISOString(),
    scale,
    activities,
    fragments,
    manifest,
    scope: SCOPE,
  };
}

mkdirSync(OUT_DIR, { recursive: true });
for (const scale of [260, 440, 620]) {
  const dataset = generate(scale, 20261212 + scale);
  const file = join(OUT_DIR, `dataset-${scale}.json`);
  writeFileSync(file, JSON.stringify(dataset), 'utf8');
  const prepCount = dataset.fragments.filter((f) => f.prep).length;
  const maxSize = Math.max(...dataset.fragments.map((f) => Buffer.byteLength(f.html, 'utf8')));
  console.log(`generated ${file}: fragments=${scale} activities=${dataset.activities.length} prep=${prepCount} maxBytes=${maxSize}`);
}
