import { check, closePage, newPage } from './lib.mjs';

const SCALE = { positions: 240, cues: 60, fixtures: 80 };

async function measure(viewport, throttling, label, ttiLimit, minVisible) {
  const handle = await newPage(viewport, SCALE);
  const { browser, context, page, url } = handle;
  if (throttling) {
    const client = await context.newCDPSession(page);
    await client.send('Network.enable');
    await client.send('Network.emulateNetworkConditions', {
      offline: false,
      latency: throttling.latency,
      downloadThroughput: Math.floor((throttling.kbps * 1000) / 8),
      uploadThroughput: Math.floor((throttling.kbps * 1000) / 8),
    });
  }
  const navigationStart = Date.now();
  await page.goto(url, { waitUntil: 'domcontentloaded' });
  await page.waitForSelector('#app[data-ready="true"]', { timeout: 20000 });
  const wallMs = Date.now() - navigationStart;
  const summary = await page.evaluate(() => window.__lightingMetrics.summary());
  const ttiMs = summary.ttiMs ?? Number.POSITIVE_INFINITY;
  const visible = summary.visibleFixturesAtTti ?? 0;
  check(`[${label}] TTI ≤ ${ttiLimit}ms`, ttiMs <= ttiLimit && wallMs <= ttiLimit + 1200,
    `tti=${ttiMs.toFixed(1)}ms wall=${wallMs}ms`);
  check(`[${label}] 可交互时可见正确灯具 ≥ ${minVisible}`, visible >= minVisible, `visible=${visible}`);
  await clientSafe(context);
  await closePage({ browser, context, page });
}

async function clientSafe(context) {
  void context;
}

export async function runTti() {
  await measure({ width: 1280, height: 800 }, null, '高速 1280', 1200, 20);
  await measure(
    { width: 480, height: 900 },
    { kbps: 1600, latency: 150 },
    '受限 480 (1.6Mbps/150ms)',
    2500,
    12,
  );
  await measure(
    { width: 1280, height: 800 },
    { kbps: 1600, latency: 150 },
    '受限 1280 (1.6Mbps/150ms)',
    2500,
    12,
  );
}
