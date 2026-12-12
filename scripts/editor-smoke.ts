import { chromium } from 'playwright';
import { join } from 'node:path';

const root = process.cwd();
const browser = await chromium.launch({
  env: { ...process.env, LD_LIBRARY_PATH: join(root, '.local', 'chromium-libs') },
});
const page = await (await browser.newContext({ viewport: { width: 1440, height: 900 } })).newPage();
const statuses: number[] = [];
page.on('response', (res) => { if (res.url().includes('illus')) statuses.push(res.status()); });
await page.goto('http://127.0.0.1:4791/editor.html', { waitUntil: 'load' });
await page.waitForSelector('.work-card');
const imgCount = await page.locator('.work-card img').count();
console.log(JSON.stringify({ imgCount, statuses }));
await browser.close();
