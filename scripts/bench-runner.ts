import { mkdir, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { gzipSync } from 'node:zlib';
import { readdirSync, readFileSync } from 'node:fs';
import { chromium } from 'playwright';
import { attachInstrumentation, clearMetrics, type ScenarioResult } from './metrics';
import { runScenario } from './scenarios';
import { assertPanelAlignment, sampleLayouts } from './layout-assert';

interface CliOptions {
  baseUrl: string;
  port: number;
  backgroundMs: number;
  iterations: number;
  volumes: string[];
  viewports: Array<{ width: number; height: number }>;
}

function parseArgs(): CliOptions {
  const args = process.argv.slice(2);
  const get = (flag: string, fallback: string): string => {
    const index = args.indexOf(flag);
    return index >= 0 && args[index + 1] ? args[index + 1] : fallback;
  };
  const port = Number(get('--port', '5179'));
  const volumes = get('--volumes', 'vol-004,vol-001,vol-002').split(',').filter(Boolean);
  const viewports = get('--viewports', '1280x800,480x900')
    .split(',')
    .map((pair) => {
      const [width, height] = pair.split('x').map(Number);
      return { width, height };
    });
  return {
    baseUrl: get('--base-url', `http://localhost:${port}`),
    port,
    backgroundMs: Number(get('--background-ms', '600')),
    iterations: Number(get('--iterations', '6')),
    volumes,
    viewports,
  };
}

async function publish(
  baseUrl: string,
  volumeId: string,
  kind: 'transcripts' | 'pages',
): Promise<number> {
  const response = await fetch(
    `${baseUrl}/api/bench/volumes/${encodeURIComponent(volumeId)}/publish`,
    {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ kind }),
    },
  );
  if (!response.ok) throw new Error(`发布修订失败: ${response.status}`);
  return ((await response.json()) as { revision: number }).revision;
}

async function fetchSnapshot(baseUrl: string, volumeId: string) {
  const response = await fetch(`${baseUrl}/api/volumes/${encodeURIComponent(volumeId)}`);
  return response.json();
}

function measureInitialBundle(): { rawKiB: number; gzipKiB: number } {
  const assetsDir = join(process.cwd(), 'dist', 'assets');
  let raw = 0;
  let gz = 0;
  for (const file of readdirSync(assetsDir)) {
    if (!/\.(js|css)$/.test(file)) continue;
    const buffer = readFileSync(join(assetsDir, file));
    raw += buffer.length;
    gz += gzipSync(buffer, { level: 9 }).length;
  }
  return { rawKiB: raw / 1024, gzipKiB: gz / 1024 };
}

const syncedScript = String.raw`
(() => {
  const badge = document.querySelector('[data-testid="sync-badge"]');
  return !!(badge && badge.textContent && badge.textContent.indexOf('已与当前修订核对') !== -1);
})();
`;

async function measureTti(baseUrl: string): Promise<number> {
  const browser = await chromium.launch({
    headless: true,
    args: ['--disable-dev-shm-usage', '--no-sandbox'],
  });
  try {
    const context = await browser.newContext({ viewport: { width: 1280, height: 800 } });
    const page = await context.newPage();
    const start = performance.now();
    await page.goto(`${baseUrl}/?volume=vol-004`, { waitUntil: 'domcontentloaded' });
    await page.waitForSelector('[data-testid="page-row"]', { timeout: 8000 });
    await page.waitForFunction(syncedScript, undefined, { timeout: 8000 });
    return performance.now() - start;
  } finally {
    await browser.close();
  }
}

async function main(): Promise<void> {
  const options = parseArgs();
  const browser = await chromium.launch({
    headless: true,
    args: ['--disable-dev-shm-usage', '--no-sandbox'],
  });
  const results: ScenarioResult[] = [];

  try {
    for (const viewport of options.viewports) {
      for (const volumeId of options.volumes) {
        const context = await browser.newContext({ viewport });
        const page = await context.newPage();
        attachInstrumentation(page);
        await page.goto(`${options.baseUrl}/?volume=${encodeURIComponent(volumeId)}`, {
          waitUntil: 'domcontentloaded',
        });
        await page.waitForFunction(syncedScript, undefined, { timeout: 8000 });
        const result = await runScenario({
          page,
          baseUrl: options.baseUrl,
          viewport,
          volumeId,
          backgroundMs: options.backgroundMs,
          iterations: options.iterations,
          publish: (kind) => publish(options.baseUrl, volumeId, kind),
          expectedRevision: async () =>
            (await fetchSnapshot(options.baseUrl, volumeId)).revision,
          snapshot: () => fetchSnapshot(options.baseUrl, volumeId),
        });
        results.push(result);
        await context.close();
      }
    }
  } finally {
    await browser.close();
  }

  const bundle = measureInitialBundle();
  const ttiMs = await measureTti(options.baseUrl);
  const layouts = await sampleLayouts(options.volumes[0]);
  const layoutChecks = assertPanelAlignment(layouts);

  const wide = results.filter((result) => result.viewport.width === 1280);
  const narrow = results.filter((result) => result.viewport.width === 480);
  const wideP95 = wide.reduce((sum, result) => sum + result.recoverMsP95, 0) / Math.max(1, wide.length);
  const narrowP95 = narrow.reduce((sum, result) => sum + result.recoverMsP95, 0) / Math.max(1, narrow.length);
  const narrowIncrease = wideP95 === 0 ? 0 : (narrowP95 - wideP95) / wideP95;
  const responsiveCheck = {
    name: '窄屏恢复 P95 增幅 ≤30%',
    ok: narrowP95 <= 800 && (narrowIncrease <= 0.3 || narrowP95 <= 50),
    detail: `宽屏 ${wideP95.toFixed(1)}ms → 窄屏 ${narrowP95.toFixed(1)}ms（${(narrowIncrease * 100).toFixed(1)}%）`,
  };

  const tierA = bundle.gzipKiB <= 340 && ttiMs <= 2200;
  const tierB = bundle.gzipKiB <= 460 && ttiMs <= 1700;
  const bundleCheck = {
    name: '首屏体积与可交互档位',
    ok: tierA || tierB,
    detail: `gzip ${bundle.gzipKiB.toFixed(1)} KiB，TTI ${ttiMs.toFixed(0)} ms（${tierA ? '档位一' : tierB ? '档位二' : '均不满足'}）`,
  };

  const report = {
    generatedAt: new Date().toISOString(),
    bundle,
    ttiMs,
    responsiveCheck,
    bundleCheck,
    layoutChecks,
    results,
  };
  await mkdir(join(process.cwd(), 'artifacts'), { recursive: true });
  await writeFile(
    join(process.cwd(), 'artifacts', 'bench-report.json'),
    JSON.stringify(report, null, 2),
  );

  let failed = 0;
  console.log(`首屏: gzip ${bundle.gzipKiB.toFixed(1)} KiB / 原始 ${bundle.rawKiB.toFixed(1)} KiB，TTI ${ttiMs.toFixed(0)} ms`);
  const allChecks = [bundleCheck, responsiveCheck, ...layoutChecks, ...results.flatMap((result) => result.checks)];
  for (const check of allChecks) {
    if (!check.ok) failed += 1;
    console.log(`  ${check.ok ? 'PASS' : 'FAIL'} ${check.name} — ${check.detail}`);
  }
  if (failed > 0) {
    console.error(`\n${failed} 项验收未达标`);
    process.exit(1);
  }
  console.log('\n全部验收项达标');
}

main().catch((error: unknown) => {
  console.error(error);
  process.exit(1);
});
