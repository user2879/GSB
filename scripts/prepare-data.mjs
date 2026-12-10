import { access, mkdir, readFile, writeFile } from 'node:fs/promises';
import { resolve } from 'node:path';

const ROOT = process.cwd();
const sourcePath = resolve(ROOT, 'data/annotations.corpus.json');
const policyPath = resolve(ROOT, 'data/host-allowlist.json');
const generatedDir = resolve(ROOT, 'src/generated');
const reportsDir = resolve(ROOT, 'reports');

try {
  await access(sourcePath);
} catch {
  console.error(`缺少注记语料：${sourcePath}\n请先运行 npm run gen:corpus。`);
  process.exit(1);
}

const corpus = JSON.parse(await readFile(sourcePath, 'utf8'));
const entries = Array.isArray(corpus) ? corpus : corpus.entries;
if (!Array.isArray(entries) || entries.length < 200) {
  throw new Error(`授权注记语料规模不足：需要至少 200 条，实际 ${Array.isArray(entries) ? entries.length : 0} 条。`);
}

const required = ['annotationId', 'location', 'lesionType', 'description', 'sources', 'reviewerSignature'];
for (const [index, entry] of entries.entries()) {
  for (const field of required) {
    if (!Object.prototype.hasOwnProperty.call(entry, field)) {
      throw new Error(`第 ${index + 1} 条注记缺少字段 ${field}。`);
    }
  }
  if (!Array.isArray(entry.sources) || entry.sources.length === 0) {
    throw new Error(`第 ${index + 1} 条注记没有影像来源条目。`);
  }
}

const summary = {
  count: entries.length,
  published: entries.filter((entry) => entry.published !== false).length,
  empty: entries.filter((entry) => entry.description === '').length,
  singleSource: entries.filter((entry) => entry.sources.length === 1).length,
  duplicateControls: entries.filter((entry) => entry.duplicateControls).length,
  nestedStructure: entries.filter((entry) => entry.nestedStructure).length,
  sourceStatus: entries.reduce((result, entry) => {
    const status = entry.sourceStatus ?? 'accepted';
    result[status] = (result[status] ?? 0) + 1;
    return result;
  }, {}),
  maxDescriptionBytes: Math.max(...entries.map((entry) => Buffer.byteLength(entry.description, 'utf8'))),
  retainedBytes: entries.reduce(
    (total, entry) =>
      total +
      Buffer.byteLength(entry.description, 'utf8') +
      Buffer.byteLength(entry.reviewerSignature, 'utf8') +
      entry.sources.reduce((sourceTotal, source) => sourceTotal + Buffer.byteLength(JSON.stringify(source), 'utf8'), 0),
    0,
  ),
};

if (summary.published < 200) throw new Error(`公开注记不足 200 条：${summary.published}`);
if (summary.empty < 1) throw new Error('语料缺少空注记文本边界条目。');
if (summary.singleSource < 1) throw new Error('语料缺少仅一个影像来源条目的边界条目。');
if (summary.duplicateControls < 1) throw new Error('语料缺少同名重复控件边界条目。');
if (summary.nestedStructure < 1) throw new Error('语料缺少嵌套结构边界条目。');
for (const status of ['relative', 'bad-protocol', 'foreign-host', 'malformed-absolute']) {
  if (!summary.sourceStatus[status]) throw new Error(`语料缺少来源地址边界类型：${status}`);
}

const policy = JSON.parse(await readFile(policyPath, 'utf8'));
await mkdir(generatedDir, { recursive: true });
await mkdir(reportsDir, { recursive: true });

await writeFile(
  resolve(generatedDir, 'corpus.json'),
  `${JSON.stringify({ schemaVersion: 1, count: entries.length, entries })}\n`,
  'utf8',
);
await writeFile(resolve(generatedDir, 'policy.json'), `${JSON.stringify(policy)}\n`, 'utf8');
await writeFile(
  resolve(reportsDir, 'corpus-summary.json'),
  `${JSON.stringify({ ...summary, retainedMiB: summary.retainedBytes / 1024 / 1024 }, null, 2)}\n`,
  'utf8',
);

console.log(JSON.stringify(summary, null, 2));
