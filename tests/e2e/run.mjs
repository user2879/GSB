import { spawn } from 'node:child_process';
import { mkdirSync } from 'node:fs';
import { chromium } from 'playwright';
import { summary, results, check } from './lib.mjs';
import { runCorrectness } from './correctness.mjs';
import { runInteraction } from './interaction.mjs';
import { runSearch, runLayout, runLifecycle } from './search-layout.mjs';
import { runTti } from './tti.mjs';

const CHROME = '/mnt/c/Program Files/Google/Chrome/Application/chrome.exe';
const CDP = 'http://127.0.0.1:9222';

async function waitCdp() {
  const deadline = Date.now() + 25000;
  while (Date.now() < deadline) {
    try {
      const response = await fetch(`${CDP}/json/version`);
      if (response.ok) return;
    } catch {
      await new Promise((resolve) => setTimeout(resolve, 300));
    }
  }
  throw new Error('chrome CDP not ready');
}

async function main() {
  mkdirSync('/tmp/chrome-cdp', { recursive: true });
  const child = spawn(CHROME, [
    '--headless=new',
    '--no-sandbox',
    '--disable-gpu',
    '--disable-background-networking',
    '--remote-debugging-port=9222',
    '--user-data-dir=C:\\temp\\chrome-cdp-e2e',
    'about:blank',
  ], { stdio: 'ignore', detached: true, windowsHide: true });
  child.unref();
  await waitCdp();

  const sizeCheck = await fetch('http://127.0.0.1:8413/').then((r) => r.ok).catch(() => false);
  check('静态服务可用 (dist 已构建)', sizeCheck);

  try {
    await runCorrectness();
    await runInteraction();
    await runSearch();
    await runLayout();
    await runLifecycle();
    await runTti();
  } finally {
    const browser = await chromium.connectOverCDP(CDP).catch(() => null);
    await browser?.close().catch(() => undefined);
  }
  await summary();
  process.exit(results.some((item) => !item.passed) ? 1 : 0);
}

main().catch((error) => {
  console.error(error);
  process.exit(1);
});
