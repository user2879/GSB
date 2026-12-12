import {
  mkdirSync, writeFileSync, rmSync, readdirSync, copyFileSync, readFileSync,
} from 'node:fs';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { runPipeline, CATEGORY_LABEL } from '../src/shared/pipeline';
import { placeholderSvg } from '../src/shared/illustrations';
import type { Dataset, PipelineResult } from '../src/shared/types';

const ROOT = join(dirname(fileURLToPath(import.meta.url)), '..');
const SCALE = process.env.DATASET_SCALE ?? '260';
const PAGE_SIZE = 20;
const PUBLIC_DIR = join(ROOT, 'dist-public');
const INTERNAL_DIR = join(ROOT, 'dist-internal-data');

function escapeHtml(s: string): string {
  return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
}

function shell(title: string, body: string, relPrefix: string): string {
  return `<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>${escapeHtml(title)}</title>
<link rel="stylesheet" href="${relPrefix}assets/public.css">
</head>
<body>
${body}
</body>
</html>
`;
}

function pager(relPrefix: string, base: string, page: number, pages: number): string {
  if (pages <= 1) return '';
  const links: string[] = [];
  const link = (p: number, label: string, disabled: boolean) => {
    if (disabled) return `<span class="pager-btn disabled">${label}</span>`;
    const href = p === 0 ? `${base}.html` : `${base}-p${p + 1}.html`;
    return `<a class="pager-btn" href="${relPrefix}${href.replace(/^activities\//, 'activities/')}">${label}</a>`;
  };
  links.push(link(page - 1, '上一页', page === 0));
  for (let p = 0; p < pages; p++) {
    if (p === page) links.push(`<span class="pager-btn current">${p + 1}</span>`);
    else links.push(link(p, String(p + 1), false));
  }
  links.push(link(page + 1, '下一页', page === pages - 1));
  return `<nav class="pager" aria-label="分页">${links.join('')}</nav>`;
}

function main(): void {
  const dataset: Dataset = JSON.parse(
    readFileSync(join(ROOT, 'data', 'datasets', `dataset-${SCALE}.json`), 'utf8'),
  );
  rmSync(PUBLIC_DIR, { recursive: true, force: true });
  rmSync(INTERNAL_DIR, { recursive: true, force: true });
  mkdirSync(join(PUBLIC_DIR, 'assets'), { recursive: true });
  mkdirSync(join(PUBLIC_DIR, 'activities'), { recursive: true });
  mkdirSync(join(PUBLIC_DIR, 'illustrations'), { recursive: true });
  mkdirSync(INTERNAL_DIR, { recursive: true });

  const results = runPipeline(dataset);
  const byActivity = new Map<string, PipelineResult[]>();
  for (const result of results) {
    const list = byActivity.get(result.fragment.activityId) ?? [];
    list.push(result);
    byActivity.set(result.fragment.activityId, list);
  }

  copyFileSync(join(ROOT, 'src', 'public', 'public.css'), join(PUBLIC_DIR, 'assets', 'public.css'));

  let localizedCount = 0;
  for (const entry of dataset.manifest.illustrations) {
    if (!entry.allowed) continue;
    writeFileSync(
      join(PUBLIC_DIR, 'illustrations', entry.file),
      placeholderSvg(entry.file, entry.sourceHost),
    );
    localizedCount += 1;
  }

  const indexCards = dataset.activities.map((activity) => {
    const list = byActivity.get(activity.id) ?? [];
    const visible = list.filter((r) => r.publicVisible).length;
    return `<a class="activity-card" href="activities/${activity.id}.html">` +
      `<h2>${escapeHtml(activity.name)}</h2>` +
      `<p>公开片段 ${visible} 段 · 编号 ${escapeHtml(activity.id)}</p></a>`;
  }).join('');

  writeFileSync(join(PUBLIC_DIR, 'index.html'), shell(
    '公益志愿联盟 · 公开活动页',
    `<header class="site-header"><h1>公益志愿联盟活动公开页</h1>` +
    `<p class="scope-note">公开范围：经审校的活动页面（不含筹备区段）</p></header>` +
    `<main class="activity-grid">${indexCards}</main>` +
    `<footer class="site-footer">本页为纯静态发布，无脚本执行</footer>`,
    '',
  ));

  for (const activity of dataset.activities) {
    const list = (byActivity.get(activity.id) ?? []).filter((r) => r.publicVisible);
    const pages = Math.max(1, Math.ceil(list.length / PAGE_SIZE));
    for (let page = 0; page < pages; page++) {
      const slice = list.slice(page * PAGE_SIZE, (page + 1) * PAGE_SIZE);
      const pagerHtml = pager('../', `activities/${activity.id}`, page, pages);
      const html = shell(
        `${activity.name} · 公益志愿联盟`,
        `<header class="site-header"><a class="back-link" href="../index.html">返回活动总览</a>` +
        `<h1>${escapeHtml(activity.name)}</h1>` +
        `<p class="scope-note">活动编号 ${escapeHtml(activity.id)}</p></header>` +
        `<main class="fragment-list">${slice.map((r) => r.safeHtml).join('\n')}</main>${pagerHtml}`,
        '../',
      );
      const name = page === 0 ? `${activity.id}.html` : `${activity.id}-p${page + 1}.html`;
      writeFileSync(join(PUBLIC_DIR, 'activities', name), html);
    }
  }

  const conclusions = results.map((r) => ({
    fragmentId: r.verdict.fragmentId,
    activityId: r.verdict.activityId,
    activityName: dataset.activities.find((a) => a.id === r.verdict.activityId)?.name ?? '',
    index: r.verdict.index,
    verdict: r.verdict.verdict,
    category: r.verdict.category,
    categoryLabel: CATEGORY_LABEL[r.verdict.category],
    reason: r.verdict.reason,
    prep: r.verdict.prep,
    placeholder: r.verdict.placeholder,
    publicVisible: r.publicVisible,
    features: r.verdict.features,
  }));
  writeFileSync(join(INTERNAL_DIR, 'conclusions.json'), JSON.stringify({
    generatedAt: new Date(0).toISOString(),
    scale: dataset.scale,
    scope: dataset.scope,
    manifest: dataset.manifest,
    activities: dataset.activities,
    conclusions,
  }));

  const counts = conclusions.reduce<Record<string, number>>((acc, c) => {
    acc[c.verdict] = (acc[c.verdict] ?? 0) + 1;
    return acc;
  }, {});
  console.log(JSON.stringify({
    scale: Number(SCALE),
    fragments: results.length,
    publicPages: readdirSync(join(PUBLIC_DIR, 'activities')).length + 1,
    localizedIllustrations: localizedCount,
    counts,
    internalData: 'dist-internal-data/conclusions.json（不随公开站点发布）',
  }, null, 2));
}

main();
