import { readFile, writeFile, mkdir, stat } from 'node:fs/promises';
import { extname, resolve } from 'node:path';

const dist = resolve(process.cwd(), 'dist');
const entry = resolve(dist, 'published/index.html');
const forbidden = [
  { label: '登记入口路径', pattern: /\/api\/registry/i },
  { label: '表单提交动作', pattern: /<form\b|formaction\s*=|action\s*=\s*["']/i },
  { label: '脚本提交调用', pattern: /\bfetch\s*\(|XMLHttpRequest|sendBeacon\s*\(/i },
  { label: '调试映射', pattern: /sourceMappingURL|\.map(?:["'?\s]|$)/i },
  { label: '源目录路径', pattern: /(?:^|["'(\s])\/src\//i },
  { label: '构建机绝对目录', pattern: /\/home\/[A-Za-z0-9._-]+\/(?:feedback|projects|workspace)\//i },
  { label: '内部登记主机字样', pattern: /registry\.internal|internal-registry|内网登记入口/i },
];

const reachable = new Set();
const queue = ['published/index.html', 'published.html'];

async function collectReferences(relativePath) {
  const absolute = resolve(dist, relativePath);
  let body;
  try {
    body = await readFile(absolute, 'utf8');
  } catch {
    return;
  }
  const references = [];
  for (const match of body.matchAll(/(?:src|href)\s*=\s*["']([^"']+)["']/g)) references.push(match[1]);
  for (const match of body.matchAll(/(?:import\s*(?:\([^)]*\)|[^;]*?from)\s*|from\s*)["'](\.?\.?\/[^"']+\.js)["']/g)) references.push(match[1]);
  for (const match of body.matchAll(/url\(\s*["']?([^"')]+)["']?\s*\)/g)) references.push(match[1]);

  for (const reference of references) {
    if (/^(?:https?:|data:|#|mailto:)/i.test(reference)) continue;
    let path = reference.split(/[?#]/)[0];
    if (!path) continue;
    if (path.startsWith('/')) path = path.slice(1);
    else {
      const baseDirectory = `/${relativePath.split('/').slice(0, -1).join('/')}`;
      path = resolve(baseDirectory, path).slice(1);
    }
    if (!path || path.endsWith('/')) continue;
    if (reachable.has(path)) continue;
    reachable.add(path);
    queue.push(path);
  }
}

reachable.add('published/index.html');
reachable.add('published.html');
while (queue.length > 0) {
  const next = queue.shift();
  if (next) await collectReferences(next);
}

const violations = [];
let totalBytes = 0;
for (const relativePath of reachable) {
  const absolute = resolve(dist, relativePath);
  let fileStat;
  try {
    fileStat = await stat(absolute);
  } catch {
    violations.push({ file: relativePath, label: '引用资源缺失', match: relativePath });
    continue;
  }
  if (!fileStat.isFile()) continue;
  totalBytes += fileStat.size;
  const body = await readFile(absolute, 'utf8').catch(() => '');
  for (const rule of forbidden) {
    const match = body.match(rule.pattern);
    if (match) violations.push({ file: relativePath, label: rule.label, match: match[0].slice(0, 160) });
  }
}

const noSourceMaps = [...reachable].every((path) => extname(path) !== '.map');
if (!noSourceMaps) violations.push({ file: 'published graph', label: '公开依赖图含 source map', match: '.map' });

const report = {
  entry: '/published/',
  reachableFiles: [...reachable].sort(),
  reachableBytes: totalBytes,
  sourceMaps: [...reachable].filter((path) => extname(path) === '.map'),
  violations,
  passed: violations.length === 0,
};

await mkdir(resolve(process.cwd(), 'reports'), { recursive: true });
await writeFile(resolve(process.cwd(), 'reports/public-artifact-audit.json'), `${JSON.stringify(report, null, 2)}\n`, 'utf8');
console.log(JSON.stringify(report, null, 2));

if (violations.length > 0) {
  console.error(`公开产物审计失败：${violations.length} 项。`);
  process.exit(1);
}
