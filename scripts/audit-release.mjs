import { readFile, readdir, stat, writeFile } from 'node:fs/promises';
import { join, relative, resolve, sep } from 'node:path';

const args = process.argv.slice(2);
const dirArgIndex = args.indexOf('--dir');
const dir = resolve(dirArgIndex >= 0 ? args[dirArgIndex + 1] : 'dist');
const publicOnly = args.includes('--public-only');
const textExtensions = new Set(['.html', '.js', '.mjs', '.css', '.json', '.svg', '.txt']);

async function walk(directory) {
  const files = [];
  for (const entry of await readdir(directory, { withFileTypes: true })) {
    const fullPath = join(directory, entry.name);
    if (entry.isDirectory()) files.push(...(await walk(fullPath)));
    else if (entry.isFile()) files.push(fullPath);
  }
  return files;
}

function countMatches(text, expression) {
  return [...text.matchAll(expression)].length;
}

const files = await walk(dir);
const fileReports = [];
const leakPatterns = [
  ['sourcemap', /sourceMappingURL/g],
  ['build-home', /\/(?:home|mnt)\/[\w./-]+/g],
  ['node-modules-path', /node_modules[/\\][\w@./-]+/g],
  ['source-ts-path', /(?:^|[^A-Za-z0-9_-])(?:src|scripts)\/[\w./-]+\.(?:ts|tsx|mjs|js)/g],
  ['debug-artifact', /dist-debug|debug\.html|internal-debug|preview-resource/gi],
];
const leakTotals = Object.fromEntries(leakPatterns.map(([name]) => [name, 0]));
let totalBytes = 0;

for (const file of files) {
  const fileStat = await stat(file);
  totalBytes += fileStat.size;
  const extension = file.slice(file.lastIndexOf('.')).toLowerCase();
  const report = { path: relative(dir, file).replaceAll(sep, '/'), bytes: fileStat.size };
  fileReports.push(report);
  if (textExtensions.has(extension)) {
    const text = await readFile(file, 'utf8');
    for (const [name, expression] of leakPatterns) {
      expression.lastIndex = 0;
      const count = countMatches(text, expression);
      if (count) {
        leakTotals[name] += count;
        report[name] = count;
      }
    }
    if (publicOnly) {
      const privateNavigation =
        countMatches(text, /\/preview\/|preview\/index\.html|data\/preview|internal-preview/gi);
      if (privateNavigation) {
        leakTotals['private-preview-entry'] = (leakTotals['private-preview-entry'] ?? 0) + privateNavigation;
        report['private-preview-entry'] = privateNavigation;
      }
    }
  }
}

const sourceMaps = files.filter((file) => file.endsWith('.map')).map((file) => relative(dir, file));
if (sourceMaps.length) leakTotals.sourcemap = (leakTotals.sourcemap ?? 0) + sourceMaps.length;

const rootHtmlPath = join(dir, 'index.html');
const shareHtmlPath = publicOnly ? rootHtmlPath : join(dir, 'share', 'index.html');
let firstScreenBytes = 0;
let firstScreenAssets = [];
try {
  const html = await readFile(shareHtmlPath, 'utf8');
  const assetPaths = [...html.matchAll(/(?:src|href)="(\/assets\/[^"#?]+\.(?:js|css))"/g)].map((match) => match[1]);
  const pending = [...new Set(assetPaths)];
  const visited = new Set();
  while (pending.length) {
    const assetPath = pending.shift();
    if (!assetPath || visited.has(assetPath)) continue;
    visited.add(assetPath);
    const fullPath = join(dir, assetPath.replace(/^\//, ''));
    firstScreenBytes += (await stat(fullPath)).size;
    if (assetPath.endsWith('.js')) {
      const script = await readFile(fullPath, 'utf8');
      for (const match of script.matchAll(/(?:from|import)\s*["'](\.?\/?(?:assets\/)?[^"']+\.js)["']/g)) {
        const imported = match[1].startsWith('/')
          ? match[1]
          : `/assets/${match[1].replace(/^\.\//, '').replace(/^assets\//, '')}`;
        if (!visited.has(imported)) pending.push(imported);
      }
    }
  }
  firstScreenAssets = [...visited];
} catch {
  // A missing route is reported below through the shared HTML report.
}

let dataReport = null;
try {
  const scorebook = JSON.parse(await readFile(join(dir, 'data', 'scorebook.json'), 'utf8'));
  const rejected = scorebook.items.filter((item) => item.status === 'rejected');
  dataReport = {
    total: scorebook.items.length,
    published: scorebook.items.filter((item) => item.status === 'published').length,
    rejected: rejected.length,
    rejectedWithHtml: rejected.filter((item) => item.html).length,
    rejectedWithAttachments: rejected.filter((item) => item.attachments.length).length,
    attachmentMismatches: scorebook.summary.attachmentMismatches,
    visibleTextAgreement: scorebook.summary.visibleTextAgreement,
  };
} catch {
  dataReport = null;
}

const sizeBudget = 300 * 1024;
const result = {
  generatedAt: new Date().toISOString(),
  directory: dir,
  publicOnly,
  htmlPresent: await stat(shareHtmlPath).then(() => true).catch(() => false),
  fileCount: files.length,
  totalBytes,
  firstScreenAssets,
  firstScreenBytes,
  firstScreenKiB: firstScreenBytes / 1024,
  sourceMaps,
  leakTotals,
  dataReport,
  passed:
    files.length > 0 &&
    leakTotals.sourcemap === 0 &&
    leakTotals['build-home'] === 0 &&
    leakTotals['node-modules-path'] === 0 &&
    leakTotals['source-ts-path'] === 0 &&
    leakTotals['debug-artifact'] === 0 &&
    (leakTotals['private-preview-entry'] ?? 0) === 0 &&
    (!dataReport || (dataReport.rejectedWithHtml === 0 && dataReport.rejectedWithAttachments === 0)) &&
    firstScreenBytes > 0 &&
    firstScreenBytes <= sizeBudget,
};

await writeFile(
  publicOnly ? 'reports/release-audit-public.json' : 'reports/release-audit.json',
  `${JSON.stringify({ ...result, files: fileReports }, null, 2)}\n`,
);
const markdown = [
  '# 公开发布范围核对',
  '',
  `- 产物目录：\`${relative(process.cwd(), dir)}\``,
  `- 文件数与总大小：${result.fileCount} / ${(result.totalBytes / 1024 / 1024).toFixed(2)} MiB`,
  `- 首屏脚本与样式：${result.firstScreenAssets.join('、')}，合计 ${result.firstScreenKiB.toFixed(1)} KiB`,
  `- Source map 命中：${leakTotals.sourcemap}`,
  `- 构建机目录命中：${leakTotals['build-home']}`,
  `- 源文件路径命中：${leakTotals['source-ts-path']}`,
  `- 调试材料/内部预览入口命中：${leakTotals['debug-artifact'] + (leakTotals['private-preview-entry'] ?? 0)}`,
  `- 拒绝项公开 HTML：${dataReport?.rejectedWithHtml ?? 'N/A'}；拒绝项公开附件：${dataReport?.rejectedWithAttachments ?? 'N/A'}`,
  `- 结论：${result.passed ? '通过' : '未通过'}`,
  '',
].join('\n');
await writeFile(
  publicOnly ? 'reports/release-audit-public.md' : 'reports/release-audit.md',
  markdown,
);

if (!result.passed) {
  console.error(JSON.stringify(result, null, 2));
  process.exitCode = 1;
} else {
  process.stdout.write(
    `release audit passed: ${result.firstScreenKiB.toFixed(1)} KiB JS+CSS, ${result.fileCount} files, ` +
      `${(result.totalBytes / 1024 / 1024).toFixed(2)} MiB total\n`,
  );
}
