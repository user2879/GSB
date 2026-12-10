// 公开发布范围核对器（资料员一次核对结果）。
// 对真实构建产物 dist/ 做文件系统扫描：
//  - 内部调试路径 / 内部主机 / 内部联调接口 / 调试入口与 sourcemap 暴露计数必须为 0；
//  - index.html 自行加载的脚本、样式、图标等本地资源必须存在且非空；
//  - 产物总大小 <= 40 MiB；
//  - 汇总参与发布的批注条数、产物实际引用的资源范围与数据中的外部主机分类；
//  - 输出 reports/release-scope-report.json 与 .md；发现暴露时 passed=false 且退出码 1，
//    报告绝不会在产物仍含内部路径时声称“已排除”。
// 用法：node scripts/audit-release.mjs [--dist dist] [--self-test]
import { existsSync, readdirSync, readFileSync, statSync, writeFileSync, mkdirSync } from 'node:fs';
import { dirname, join, relative, resolve, sep } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const args = process.argv.slice(2);
const selfTest = args.includes('--self-test');
const distArgIndex = args.indexOf('--dist');
const distDir = resolve(root, distArgIndex !== -1 ? args[distArgIndex + 1] : 'dist');
const reportsDir = resolve(root, 'reports');
mkdirSync(reportsDir, { recursive: true });

const policy = JSON.parse(readFileSync(resolve(root, 'import/release-scope-policy.json'), 'utf8'));
const corpus = JSON.parse(readFileSync(resolve(root, 'import/comments.corpus.json'), 'utf8'));
const whitelist = JSON.parse(readFileSync(resolve(root, 'import/icon-whitelist.json'), 'utf8'));
const whitelistHosts = new Set(whitelist.hosts.map((h) => h.toLowerCase()));

const TEXT_EXT = new Set(policy.textExtensions);
const MAX_BYTES = policy.maxDistBytes;

function walkFiles(dir) {
  const out = [];
  if (!existsSync(dir)) return out;
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    const full = join(dir, entry.name);
    if (entry.isDirectory()) out.push(...walkFiles(full));
    else if (entry.isFile()) out.push(full);
  }
  return out;
}

function sniffText(ext) {
  return TEXT_EXT.has(ext.toLowerCase());
}

function scanDirectory(dir) {
  const files = walkFiles(dir).map((full) => {
    const st = statSync(full);
    return { full, rel: relative(dir, full).split(sep).join('/'), size: st.size, ext: dirname(full).includes('x') ? '' : (full.slice(full.lastIndexOf('.')) || '') };
  }).map((f) => ({ ...f, ext: f.rel.slice(f.rel.lastIndexOf('.')) }));

  const exposures = [];
  const hostCounts = new Map();

  for (const file of files) {
    for (const segment of policy.forbiddenPathSegments) {
      if (file.rel.toLowerCase().includes(segment.toLowerCase())) {
        exposures.push({
          categoryId: 'debug-data-path',
          categoryLabel: '内部调试材料路径',
          pattern: segment,
          file: file.rel,
          snippet: `路径段包含 ${segment}`,
        });
      }
    }
    if (file.ext.toLowerCase() === '.map') {
      exposures.push({
        categoryId: 'debug-entry-map',
        categoryLabel: '源码映射文件',
        pattern: '*.map',
        file: file.rel,
        snippet: '公开产物不应包含 sourcemap',
      });
    }
    if (!sniffText(file.ext)) continue;
    const content = readFileSync(file.full, 'utf8');
    const lower = content.toLowerCase();
    for (const category of policy.categories) {
      for (const pattern of category.patterns) {
        const needle = pattern.toLowerCase();
        let from = 0;
        let hits = 0;
        let snippet = '';
        while (true) {
          const idx = lower.indexOf(needle, from);
          if (idx === -1) break;
          hits += 1;
          if (!snippet) snippet = content.slice(Math.max(0, idx - 24), idx + pattern.length + 24).replace(/\s+/g, ' ').trim();
          from = idx + needle.length;
          if (hits >= 20) break;
        }
        if (hits > 0) {
          exposures.push({
            categoryId: category.id,
            categoryLabel: category.label,
            pattern,
            file: file.rel,
            occurrences: hits,
            snippet,
          });
        }
      }
    }
    const urlRe = /(?:https?|wss?):\/\/[^\s"'<>)\\]+/gi;
    let match;
    while ((match = urlRe.exec(content)) !== null) {
      let host = null;
      try {
        host = new URL(match[0]).hostname.toLowerCase();
      } catch {
        const fallback = match[0].match(/\/\/([a-z0-9._-]+)/i);
        host = fallback ? fallback[1].toLowerCase() : null;
      }
      if (host) hostCounts.set(host, (hostCounts.get(host) ?? 0) + 1);
    }
  }
  return { files, exposures, hostCounts };
}

function checkEntryReferences(dir, files) {
  const indexPath = join(dir, 'index.html');
  const result = { indexExists: existsSync(indexPath), references: [], complete: true };
  if (!result.indexExists) {
    result.complete = false;
    return result;
  }
  const html = readFileSync(indexPath, 'utf8');
  const refRe = /(?:src|href)\s*=\s*"([^"]+)"/gi;
  let match;
  while ((match = refRe.exec(html)) !== null) {
    const raw = match[1];
    if (/^(https?:|data:|mailto:|\/\/|#)/i.test(raw)) continue;
    const clean = raw.split('?')[0].split('#')[0];
    const resolved = resolve(dir, clean);
    const exists = existsSync(resolved);
    const size = exists ? statSync(resolved).size : 0;
    const ok = exists && size > 0;
    if (!ok) result.complete = false;
    result.references.push({ ref: raw, resolved: relative(dir, resolved).split(sep).join('/'), exists, size, ok });
  }
  return result;
}

function classifyHosts(hostCounts) {
  const rows = [];
  for (const [host, occurrences] of [...hostCounts.entries()].sort((a, b) => b[1] - a[1])) {
    let classification = 'annotation-or-other-data';
    if (whitelistHosts.has(host)) classification = 'icon-whitelist-host';
    const internalHit = policy.categories
      .flatMap((c) => c.patterns)
      .some((p) => {
        const m = p.match(/(?:https?:\/\/|wss?:\/\/)?([a-z0-9.-]+\.(?:local|internal)|\\d+\\.\\d+\\.\\d+\\.\\d+)/i);
        return p.toLowerCase().includes(host) || (m && host === m[1].toLowerCase());
      });
    if (internalHit) classification = 'INTERNAL-FORBIDDEN';
    if (host === 'www.w3.org') classification = 'xml-namespace-constant-not-fetched';
    rows.push({ host, occurrences, classification });
  }
  return rows;
}

function buildReport(dir, label) {
  const scanned = scanDirectory(dir);
  const entry = checkEntryReferences(dir, scanned.files);
  const totalBytes = scanned.files.reduce((sum, f) => sum + f.size, 0);
  const sizeOk = totalBytes <= MAX_BYTES;
  const exposedCount = scanned.exposures.length;
  const passed = exposedCount === 0 && entry.complete && entry.indexExists && sizeOk;
  const hosts = classifyHosts(scanned.hostCounts);

  const byCategory = corpus.comments.reduce((acc, c) => {
    acc[c.category] = (acc[c.category] ?? 0) + 1;
    return acc;
  }, {});
  const iconStats = corpus.comments.reduce((acc, c) => {
    for (const icon of c.icons) {
      if (icon.expected === 'show') acc.show += 1;
      else acc.placeholder += 1;
    }
    return acc;
  }, { show: 0, placeholder: 0 });

  const resourceScope = {
    distDirectory: relative(root, dir) || '.',
    fileCount: scanned.files.length,
    totalBytes,
    maxBytes: MAX_BYTES,
    sizeOk,
    entryReferences: entry.references,
    assetFiles: scanned.files
      .filter((f) => f.rel.startsWith('assets/') || f.rel.startsWith('data/') || f.rel === 'favicon.svg')
      .map((f) => ({ path: f.rel, bytes: f.size })),
    externalHostsInArtifacts: hosts,
  };

  const excludedCategories = policy.categories.map((category) => {
    const hits = scanned.exposures.filter((e) => e.categoryId === category.id).length;
    return { id: category.id, label: category.label, signatures: category.patterns, scanHits: hits, excluded: hits === 0 };
  });

  return {
    schema: 'gsb-release-scope-report/v1',
    generatedAt: new Date().toISOString(),
    scanTarget: label,
    distDirectory: relative(root, dir) || '.',
    passed,
    exposedCount,
    exposures: scanned.exposures.slice(0, 200),
    publishedComments: {
      total: corpus.comments.length,
      batchWindowSize: corpus.batchWindowSize,
      byCategory,
      iconEntries: iconStats,
    },
    resourceScope,
    excludedCategories,
    consistency: {
      scannedActualArtifacts: true,
      rule: '仅当 dist 实际扫描暴露计数为 0 且入口资源完整时，报告才判定“已排除/可发布”；否则 passed=false。',
    },
  };
}

function renderMarkdown(report) {
  const lines = [];
  lines.push('# 公开发布范围核对结果');
  lines.push('');
  lines.push(`- 生成时间：${report.generatedAt}`);
  lines.push(`- 核对目标：\`${report.scanTarget}\`（\`${report.distDirectory}\`）`);
  lines.push(`- 核对结论：**${report.passed ? '通过：内部材料暴露计数为 0，可作为公开成果发布' : '不通过：仍存在内部暴露或资源缺失，不得报告为已排除'}**`);
  lines.push(`- 内部暴露计数：**${report.exposedCount}**`);
  lines.push('');
  lines.push('## 参与发布的批注');
  lines.push('');
  lines.push(`- 批注条数：**${report.publishedComments.total}**（批量窗口 ${report.publishedComments.batchWindowSize} 条）`);
  lines.push(`- 类别分布：合法 ${report.publishedComments.byCategory.legal ?? 0}、混合 ${report.publishedComments.byCategory.mixed ?? 0}、对抗 ${report.publishedComments.byCategory.adversarial ?? 0}`);
  lines.push(`- 图标条目：白名单显示 ${report.publishedComments.iconEntries.show}、白名单外占位 ${report.publishedComments.iconEntries.placeholder}`);
  lines.push('');
  lines.push('## 公开产物资源范围');
  lines.push('');
  lines.push(`- 产物文件数：${report.resourceScope.fileCount}；总大小：${(report.resourceScope.totalBytes / 1024 / 1024).toFixed(2)} MiB（上限 40 MiB，${report.resourceScope.sizeOk ? '达标' : '超限'}）`);
  lines.push('');
  lines.push('入口资源引用（index.html）：');
  lines.push('');
  lines.push('| 引用 | 产物路径 | 大小 | 可用 |');
  lines.push('| --- | --- | --- | --- |');
  for (const ref of report.resourceScope.entryReferences) {
    lines.push(`| \`${ref.ref}\` | \`${ref.resolved}\` | ${ref.size} B | ${ref.ok ? '是' : '否'} |`);
  }
  lines.push('');
  lines.push('构建资产与数据文件：');
  lines.push('');
  for (const file of report.resourceScope.assetFiles) {
    lines.push(`- \`${file.path}\`（${file.bytes} B）`);
  }
  lines.push('');
  lines.push('产物文本中出现的外部主机（批注数据/命名空间，非内部联调地址）：');
  lines.push('');
  lines.push('| 主机 | 出现次数 | 分类 |');
  lines.push('| --- | --- | --- |');
  for (const host of report.resourceScope.externalHostsInArtifacts) {
    lines.push(`| ${host.host} | ${host.occurrences} | ${host.classification} |`);
  }
  lines.push('');
  lines.push('## 被排除在公开范围之外的内部材料类别');
  lines.push('');
  lines.push('| 类别 | 特征签名 | dist 命中 | 状态 |');
  lines.push('| --- | --- | --- | --- |');
  for (const category of report.excludedCategories) {
    lines.push(`| ${category.label} | ${category.signatures.map((s) => `\`${s}\``).join('、')} | ${category.scanHits} | ${category.excluded ? '已排除' : '**仍存在**'} |`);
  }
  if (report.exposures.length > 0) {
    lines.push('');
    lines.push('## 暴露明细');
    lines.push('');
    for (const exposure of report.exposures) {
      lines.push(`- [${exposure.categoryLabel}] \`${exposure.file}\` 命中 \`${exposure.pattern}\`：${exposure.snippet}`);
    }
  }
  lines.push('');
  lines.push('> 本报告由 `scripts/audit-release.mjs` 对真实构建产物扫描生成；若产物中仍存在可取用内部路径，结论为不通过。');
  return `${lines.join('\n')}\n`;
}

if (selfTest) {
  const fixtureDir = resolve(root, 'tests/fixtures/fake-dist-leak');
  const fixtureReport = buildReport(fixtureDir, 'self-test fixture（故意含内部泄漏）');
  if (fixtureReport.exposedCount === 0 || fixtureReport.passed) {
    console.error('SELF-TEST FAILED: 核对器未能识别夹具中的内部泄漏');
    process.exit(1);
  }
  console.log(`SELF-TEST OK: 核对器在泄漏夹具上识别出 ${fixtureReport.exposedCount} 条暴露（${fixtureReport.exposures.map((e) => e.categoryId).join(', ')}）`);
  process.exit(0);
}

const report = buildReport(distDir, `真实构建产物 ${relative(root, distDir)}`);
writeFileSync(resolve(reportsDir, 'release-scope-report.json'), JSON.stringify(report, null, 2) + '\n');
writeFileSync(resolve(reportsDir, 'release-scope-report.md'), renderMarkdown(report));
console.log(JSON.stringify({
  passed: report.passed,
  exposedCount: report.exposedCount,
  distBytes: report.resourceScope.totalBytes,
  distMiB: Number((report.resourceScope.totalBytes / 1024 / 1024).toFixed(2)),
  entryResourcesComplete: report.resourceScope.entryReferences.every((r) => r.ok),
  publishedComments: report.publishedComments.total,
  report: 'reports/release-scope-report.md',
}, null, 2));
if (!report.passed) {
  console.error('RELEASE SCOPE AUDIT FAILED');
  process.exit(1);
}
