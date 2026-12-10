import { mkdir, writeFile } from 'node:fs/promises';
import { resolve } from 'node:path';

const COUNT = 240;
const ROOT = process.cwd();
const DATA_FILE = resolve(ROOT, 'data/annotations.corpus.json');

const lesionTypes = ['起甲', '空鼓', '酥碱'];
const walls = ['北壁', '南壁', '东壁', '西壁', '西侧龛', '藻井'];
const reviewers = ['赵砚秋', '贺兰舟', '沈砾', '苏云阶', '闻雪汀', '顾临川'];
const inspectionMethods = ['斜射光复核', '红外影像比对', '侧光湿印检查', '微距影像复核'];
const advice = [
  '建议先做边缘加固，再按周复测翘起范围。',
  '建议保持洞窟湿度稳定，待表面盐分回降后再做回贴。',
  '建议先记录空鼓边界，七日后复测是否扩展。',
  '建议由复核人现场确认注浆孔位后再实施干预。',
];

const pad = (value, length) => String(value).padStart(length, '0');

function sourceStatusFor(index) {
  if (index % 53 === 17) return 'relative';
  if (index % 59 === 23) return 'bad-protocol';
  if (index % 61 === 29) return 'foreign-host';
  if (index % 67 === 31) return 'malformed-absolute';
  return 'accepted';
}

function acceptedSource(index, slot) {
  const cave = pad((index % 12) + 1, 2);
  const revision = (index % 7) + 1;
  return {
    url: `https://assets.mural-archive.example/plates/cave-${cave}/lesion-${pad(index, 4)}-${slot}.jpg?rev=${revision}`,
    label: `${inspectionMethods[(index + slot) % inspectionMethods.length]} · 图版 ${pad(index, 4)}-${slot}`,
  };
}

function makeSources(index, status) {
  if (status !== 'accepted') {
    const relative = `media/plates/cave-${pad((index % 12) + 1, 2)}/lesion-${pad(index, 4)}.jpg`;
    const badProtocol = `javascript:window.__sourceOpened=${index}`;
    const foreign = `https://plates.unapproved-source.example.net/cave-${pad((index % 12) + 1, 2)}/lesion-${pad(index, 4)}.jpg`;
    const malformed = `https:/assets.mural-archive.example/plates/cave-${pad((index % 12) + 1, 2)}/lesion-${pad(index, 4)}.jpg`;
    const value = status === 'relative' ? relative : status === 'bad-protocol' ? badProtocol : status === 'foreign-host' ? foreign : malformed;
    return [{ url: value, label: `现场来源待复核 · ${pad(index, 4)}` }];
  }

  if (index % 7 === 0) {
    return [acceptedSource(index, 1)];
  }

  if (index % 13 === 0) {
    const source = acceptedSource(index, 1);
    return [source, { ...source }];
  }

  const count = 2 + (index % 3);
  return Array.from({ length: count }, (_, slot) => acceptedSource(index, slot + 1));
}

function makeDescription(index, type) {
  if (index % 31 === 0) {
    return { description: '', blockTypes: [], declaredEmpty: true };
  }

  const cave = pad((index % 12) + 1, 2);
  const lesionSize = `${12 + (index * 7) % 118}.${index % 10}`;
  const paragraphOne = `${walls[index % walls.length]}第 ${pad((index % 27) + 1, 3)} 处发现${type}，沿画面层边缘可见长约 ${lesionSize} cm 的翘起带；${advice[index % advice.length]}`;
  const quote = `${inspectionMethods[index % inspectionMethods.length]}记录：边缘未见新鲜脱落，病害边界以蓝色描线标记，复核时请沿标记逐段核对。`;
  const paragraphThree = `本处与邻近第 ${pad(((index + 3) % 27) + 1, 3)} 处病害保持独立编号，影像来源与签名随本次注记一并报送。`;
  const parts = [paragraphOne];
  const blockTypes = ['paragraph'];

  if (index % 3 !== 0) {
    parts.push(quote);
    blockTypes.push('blockquote');
  }

  parts.push(paragraphThree);
  blockTypes.push('paragraph');

  if (index % 19 === 0) {
    parts.push(`补充观察：洞窟 ${cave} 的温湿度记录显示上午相对湿度 ${45 + (index % 18)}%，午后回降；该段文字用于核对换行、标点与来源条目次序。`);
    blockTypes.push('paragraph');
  }

  if (index % 47 === 0) {
    parts.push('边界记录：原文包含 <script>window.__muralUnsafe = true</script>、& 与引号“”等字面字符，成果页须按文字显示而不是执行。');
    blockTypes.push('paragraph');
  }

  if (index % 23 === 0) {
    parts.push('长段复核：'.repeat(10) + `第 ${pad(index, 4)} 条注记在连续提交流程中必须保持完整，不得因队列等待而截断、改写或把来源条目合并。`);
    blockTypes.push('paragraph');
  }

  return {
    description: parts.join('\n\n'),
    blockTypes,
    declaredEmpty: false,
  };
}

const entries = Array.from({ length: COUNT }, (_, offset) => {
  const index = offset + 1;
  const type = lesionTypes[offset % lesionTypes.length];
  const cave = pad((index % 12) + 1, 2);
  const wall = walls[offset % walls.length];
  const position = `第 ${pad(((index - 1) % 27) + 1, 3)} 处`;
  const annotationId = `GSB-MB-${pad(index, 4)}`;
  const sourceStatus = sourceStatusFor(index);
  const sources = makeSources(index, sourceStatus);
  const { description, blockTypes, declaredEmpty } = makeDescription(index, type);

  return {
    annotationId,
    sourceId: annotationId,
    location: `第 ${cave} 窟 / ${wall} / ${position}`,
    lesionType: type,
    description,
    blockTypes,
    sources,
    sourceStatus,
    reviewerSignature: `复核人：${reviewers[offset % reviewers.length]} · 2026-12-${pad((offset % 9) + 1, 2)}`,
    published: sourceStatus === 'accepted',
    declaredEmpty,
    declaredSingleSource: sources.length === 1,
    duplicateControls: index % 13 === 0 && sourceStatus === 'accepted',
    nestedStructure: index % 9 === 0,
  };
});

const corpus = {
  schemaVersion: 1,
  generatedBy: 'scripts/generate-corpus.mjs',
  generatedFor: '石窟壁画修复组授权注记语料',
  count: entries.length,
  entries,
};

await mkdir(resolve(ROOT, 'data'), { recursive: true });
await writeFile(DATA_FILE, `${JSON.stringify(corpus, null, 2)}\n`, 'utf8');

const counts = entries.reduce(
  (summary, entry) => {
    summary.sourceStatus[entry.sourceStatus] = (summary.sourceStatus[entry.sourceStatus] ?? 0) + 1;
    if (entry.declaredEmpty) summary.empty += 1;
    if (entry.declaredSingleSource) summary.singleSource += 1;
    if (entry.duplicateControls) summary.duplicateControls += 1;
    if (entry.nestedStructure) summary.nestedStructure += 1;
    if (entry.published) summary.published += 1;
    return summary;
  },
  { sourceStatus: {}, empty: 0, singleSource: 0, duplicateControls: 0, nestedStructure: 0, published: 0 },
);

console.log(JSON.stringify({ file: DATA_FILE, count: entries.length, ...counts }, null, 2));
