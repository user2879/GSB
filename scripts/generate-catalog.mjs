import { existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const catalogDir = join(root, 'catalog');
const imageDir = join(catalogDir, 'images');
const speciesPath = join(catalogDir, 'species.json');
const manifestPath = join(catalogDir, 'cache-manifest.json');
const force = process.argv.includes('--force') || process.env.FORCE_GENERATE === '1';

const SPECIES_COUNT = 648;
const IMAGE_VERSION_COUNT = 168;
const CATALOG_ID = 'CAT-FIELD-20261211-01';
const CATALOG_REVISION = 'R20261211';
const CACHE_NAME = 'field-species-atlas-shell-68484334fe64';

const keySchema = [
  {
    id: 'leafShape',
    label: '叶形',
    options: ['卵形', '披针形', '心形', '掌状裂叶', '线形', '二回羽状复叶'],
  },
  {
    id: 'inflorescence',
    label: '花序',
    options: ['总状花序', '圆锥花序', '伞形花序', '头状花序', '穗状花序', '聚伞花序'],
  },
  {
    id: 'leafArrangement',
    label: '叶序',
    options: ['互生', '对生', '轮生', '基生'],
  },
  {
    id: 'petalColor',
    label: '花色',
    options: ['白色', '黄色', '紫色', '红色', '蓝紫色', '绿色'],
  },
  {
    id: 'fruitType',
    label: '果实',
    options: ['核果', '蒴果', '浆果', '翅果', '荚果', '瘦果'],
  },
  {
    id: 'stipule',
    label: '托叶',
    options: ['有托叶'],
    singleton: true,
  },
];

const overrideNames = new Map([
  [1, '高山青冈'],
  [2, '高山栎'],
  [3, '高山栲'],
  [4, '高山石栎'],
  [6, '高山绣线菊'],
  [16, '高山忍冬'],
  [17, '高山栒子'],
  [18, '高山花楸'],
  [91, '高山浮萍'],
  [120, '溪边榛'],
  [180, '溪边慈姑'],
]);

const prefixes = ['高山', '溪边', '林下', '谷地', '岩坡', '湿地', '云岭', '北坡', '南麓', '河滩'];
const suffixes = [
  '青冈', '栎', '栲', '石栎', '绣线菊', '忍冬', '栒子', '花楸', '荚蒾', '杜鹃',
  '越橘', '柳', '杨', '桦', '榛', '鹅耳枥', '水青冈', '柯', '木姜子', '山胡椒',
  '润楠', '樟', '冬青', '卫矛', '槭', '椴', '榆', '朴', '桑', '榕',
  '木兰', '含笑', '五味子', '猕猴桃', '铁线莲', '银莲花', '毛茛', '堇菜', '龙胆', '报春',
  '紫菀', '千里光', '薹草', '苔草', '灯心草', '慈姑', '浮萍', '眼子菜', '香蒲', '芦苇',
  '芒', '荻', '菖蒲', '鸢尾', '百合', '黄精', '重楼', '天南星', '细辛', '马先蒿',
];

function padId(value, width = 3) {
  return String(value).padStart(width, '0');
}

function generatedName(index) {
  if (overrideNames.has(index)) return overrideNames.get(index);
  const prefix = prefixes[Math.floor((index - 1) / suffixes.length) % prefixes.length];
  const suffix = suffixes[(index - 1) % suffixes.length];
  return `${prefix}${suffix}`;
}

function keyValues(index) {
  return {
    leafShape: keySchema[0].options[(index + 4) % 6],
    inflorescence: keySchema[1].options[(index + 1) % 6],
    leafArrangement: keySchema[2].options[(index - 1) % 4],
    petalColor: keySchema[3].options[index % 6],
    fruitType: keySchema[4].options[(index - 1) % 6],
    stipule: keySchema[5].options[0],
  };
}

const noImageIndexes = new Set([
  17, 29, 41, 53, 65, 77, 103, 115, 132, 145, 158, 171,
]);
for (let index = 188; noImageIndexes.size < 45; index += 13) noImageIndexes.add(index);

function imageFormat(resourceIndex) {
  if (resourceIndex === 168) return 'jpeg';
  if (resourceIndex === 112) return 'webp';
  return resourceIndex % 4 === 0 ? 'webp' : 'jpeg';
}

function targetBytes(resourceIndex) {
  if (resourceIndex === 112) return 1_104_000;
  if (resourceIndex === 168) return 632_561;
  const mixed = (resourceIndex * 2654435761) >>> 0;
  return 81_920 + (mixed % 140_000);
}

function buildText(index, name, keys, version) {
  const traits = `叶${keys.leafShape}、${keys.inflorescence}、${keys.leafArrangement}、花${keys.petalColor}、果实为${keys.fruitType}、${keys.stipule}`;
  if (!version) {
    return `${name}：${traits}。离线资料确认该物种没有可核对的本地图片，列表与查看器均标记“资料无图”。登记时请以编号、识别键与纸质清单复核。`;
  }
  return `${name}：${traits}。离线说明所载图片版本为 ${version}，与离线缓存清单中的版本一致；请点开本地图片核对叶形与花序后再登记。`;
}

function makeImageFiles(resources) {
  const templates = JSON.parse(readFileSync(join(root, 'scripts/image-templates.json'), 'utf8'));
  mkdirSync(imageDir, { recursive: true });
  for (const resource of resources) {
    if (resource.kind !== 'image') continue;
    const format = resource.mediaType === 'image/webp' ? 'webp' : 'jpeg';
    const extension = format === 'jpeg' ? 'jpg' : 'webp';
    const templateList = templates[format];
    const template = templateList[(resource.index - 1) % templateList.length];
    const base = Buffer.from(template.data.slice(template.data.indexOf(',') + 1), 'base64');
    const bytes = resource.bytes;
    if (bytes < base.length) throw new Error(`图片目标体积过小：${resource.path}`);
    const padding = Buffer.alloc(bytes - base.length);
    for (let offset = 0; offset < padding.length; offset += 4096) padding[offset] = resource.index & 0xff;
    const file = Buffer.concat([base, padding]);
    writeFileSync(join(imageDir, `atlas-${padId(resource.index)}.${extension}`), file);
  }
}

function generate() {
  const species = [];
  const resources = Array.from({ length: IMAGE_VERSION_COUNT }, (_, offset) => {
    const index = offset + 1;
    const format = imageFormat(index);
    return {
      id: `image-${padId(index)}`,
      index,
      kind: 'image',
      path: `images/atlas-${padId(index)}.${format === 'jpeg' ? 'jpg' : 'webp'}`,
      version: `IMG-V20261211-${padId(index)}`,
      mediaType: format === 'jpeg' ? 'image/jpeg' : 'image/webp',
      bytes: targetBytes(index),
      speciesIds: [],
    };
  });

  let noImageSeen = 0;
  for (let index = 1; index <= SPECIES_COUNT; index += 1) {
    const name = generatedName(index);
    const keys = keyValues(index);
    const noImage = noImageIndexes.has(index);
    if (noImage) noImageSeen += 1;
    const ordinal = index - noImageSeen;
    const resource = noImage ? null : resources[(ordinal - 1) % IMAGE_VERSION_COUNT];
    if (resource) resource.speciesIds.push(`SP-${padId(index, 4)}`);
    const image = resource ? {
      path: resource.path,
      version: resource.version,
      mediaType: resource.mediaType,
      bytes: resource.bytes,
    } : null;
    species.push({
      id: `SP-${padId(index, 4)}`,
      name,
      keys,
      image,
      offlineDescription: buildText(index, name, keys, image?.version ?? null),
    });
  }

  const manifestResources = resources.map(({ index: _index, ...resource }) => resource);
  manifestResources.push({
    id: 'catalog-species',
    kind: 'catalog',
    path: 'species.json',
    version: CATALOG_REVISION,
    mediaType: 'application/json',
    bytes: 0,
  });

  const document = {
    catalogId: CATALOG_ID,
    revision: CATALOG_REVISION,
    generatedAt: '2026-12-11T00:00:00.000Z',
    keySchema,
    species,
    meta: {
      speciesCount: species.length,
      imageResourceCount: resources.length,
      noImageCount: noImageIndexes.size,
      singletonKeys: keySchema.filter((key) => key.singleton).map((key) => key.id),
    },
  };

  const catalogResource = manifestResources.find((resource) => resource.kind === 'catalog');
  catalogResource.bytes = Buffer.byteLength(JSON.stringify(document));

  const manifest = {
    catalogId: CATALOG_ID,
    revision: CATALOG_REVISION,
    cacheName: CACHE_NAME,
    generatedAt: document.generatedAt,
    resources: manifestResources,
  };

  mkdirSync(catalogDir, { recursive: true });
  writeFileSync(speciesPath, JSON.stringify(document));
  writeFileSync(manifestPath, JSON.stringify(manifest));
  makeImageFiles(resources);
  console.log(`生成图鉴资料：${species.length} 条，图片 ${resources.length} 份，无图 ${noImageIndexes.size} 条。`);
}

const complete = existsSync(speciesPath)
  && existsSync(manifestPath)
  && existsSync(join(imageDir, 'atlas-001.jpg'))
  && existsSync(join(imageDir, 'atlas-168.jpg'));

if (force) {
  rmSync(catalogDir, { recursive: true, force: true });
  generate();
} else if (!complete) {
  generate();
} else {
  console.log('图鉴资料已存在，跳过生成；设置 FORCE_GENERATE=1 可重建。');
}
