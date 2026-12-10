#!/usr/bin/env node
// 极端形态与大小档性能矩阵：每个样本使用全新 Chromium 进程，采样该浏览器树渲染进程峰值 RSS，
// 并按任务书第 5/6 条的允许组合判定 P95 与内存。
import { chromium } from 'playwright-core';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const REPORTS = path.join(ROOT, 'reports');
fs.mkdirSync(REPORTS, { recursive: true });
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const readJson = (file) => JSON.parse(fs.readFileSync(file, 'utf8'));
const manifest = readJson(path.join(ROOT, 'import', 'manifest.json'));
const docById = new Map(manifest.docs.map((doc) => [doc.docId, doc]));

function resolveChromium() {
  if (process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE && fs.existsSync(process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE)) {
    return process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE;
  }
  const homeRoot = '/home/zsl/.feedback/runtime-home';
  if (fs.existsSync(homeRoot)) {
    for (const home of fs.readdirSync(homeRoot)) {
      const pwDir = path.join(homeRoot, home, '.cache', 'ms-playwright');
      if (!fs.existsSync(pwDir)) continue;
      for (const build of fs.readdirSync(pwDir)) {
        const candidate = path.join(pwDir, build, 'chrome-linux64', 'chrome');
        if (fs.existsSync(candidate)) return candidate;
      }
    }
  }
  for (const candidate of ['/usr/bin/chromium', '/usr/bin/chromium-browser', '/usr/bin/google-chrome']) {
    if (fs.existsSync(candidate)) return candidate;
  }
  throw new Error('Chromium executable not found');
}

function resolveLibraryPath() {
  const dir = path.join(ROOT, '.browser-libs-root', 'usr', 'lib', 'x86_64-linux-gnu');
  return fs.existsSync(dir) ? dir : '';
}

function startServer() {
  const child = spawn(process.execPath, [path.join(ROOT, 'scripts', 'serve-public.mjs'), '0'], {
    cwd: ROOT,
    stdio: ['ignore', 'pipe', 'pipe'],
  });
  return new Promise((resolve, reject) => {
    let output = '';
    const onData = (chunk) => {
      output += chunk.toString();
      const match = output.match(/public server ready http:\/\/127\.0\.0\.1:(\d+)\//);
      if (match) {
        child.stdout.off('data', onData);
        resolve({ child, port: Number(match[1]) });
      }
    };
    child.stdout.on('data', onData);
    child.stderr.on('data', () => {});
    child.on('error', reject);
    setTimeout(() => reject(new Error('static server start timeout')), 15000);
  });
}

class PeakSampler {
  constructor(rootPid) {
    this.rootPid = rootPid;
    this.samples = [];
    this.timer = null;
  }

  readProcesses() {
    const processes = new Map();
    for (const name of fs.readdirSync('/proc')) {
      if (!/^\d+$/.test(name)) continue;
      const pid = Number(name);
      try {
        const stat = fs.readFileSync(`/proc/${pid}/stat`, 'utf8');
        const fields = stat.slice(stat.indexOf(')') + 2).split(' ');
        const status = fs.readFileSync(`/proc/${pid}/status`, 'utf8');
        const rssMatch = status.match(/VmRSS:\s+(\d+)\s+kB/);
        const cmdline = fs.readFileSync(`/proc/${pid}/cmdline`, 'utf8').replaceAll('\0', ' ');
        processes.set(pid, { ppid: Number(fields[1]), rssKb: rssMatch ? Number(rssMatch[1]) : 0, cmdline });
      } catch {
        // Process exited while sampling.
      }
    }
    return processes;
  }

  treePids(processes) {
    const keep = new Set([this.rootPid]);
    let changed = true;
    while (changed) {
      changed = false;
      for (const [pid, info] of processes) {
        if (info.ppid && keep.has(info.ppid) && !keep.has(pid)) {
          keep.add(pid);
          changed = true;
        }
      }
    }
    return keep;
  }

  start() {
    this.timer = setInterval(() => {
      const processes = this.readProcesses();
      const tree = this.treePids(processes);
      let rendererKb = 0;
      let treeKb = 0;
      for (const pid of tree) {
        const info = processes.get(pid);
        if (!info) continue;
        treeKb += info.rssKb;
        if (/--type=renderer/.test(info.cmdline)) rendererKb = Math.max(rendererKb, info.rssKb);
      }
      this.samples.push({ rendererKb, treeKb });
    }, 50);
  }

  stop() {
    if (this.timer) clearInterval(this.timer);
  }

  peak() {
    return {
      rendererMiB: Number((Math.max(0, ...this.samples.map((sample) => sample.rendererKb)) / 1024).toFixed(1)),
      treeMiB: Number((Math.max(0, ...this.samples.map((sample) => sample.treeKb)) / 1024).toFixed(1)),
    };
  }
}

function percentile95(values) {
  const sorted = [...values].sort((a, b) => a - b);
  const index = Math.min(sorted.length - 1, Math.ceil(0.95 * sorted.length) - 1);
  return sorted[index];
}

function evaluateBand(band, p95Ms, rssMiB) {
  const timeSec = p95Ms / 1000;
  if (band === 'le128') {
    const strict = timeSec <= 0.9 && rssMiB <= 384;
    const timeRelaxedMemory = timeSec <= 0.6 && rssMiB <= 448;
    const memoryRelaxedTime = rssMiB <= 320 && timeSec <= 1.2;
    const hardOuter = timeSec <= 1.2 && rssMiB <= 448;
    return {
      pass: hardOuter && (strict || timeRelaxedMemory || memoryRelaxedTime),
      combo: strict ? 'strict-900ms-384MiB' : timeRelaxedMemory ? 'time-relax-600ms-448MiB' : memoryRelaxedTime ? 'memory-relax-320MiB-1200ms' : 'none',
      limits: { timeStrictSec: 0.9, rssStrictMiB: 384, timeHardSec: 1.2, rssHardMiB: 448 },
    };
  }
  const strict = timeSec <= 2.4 && rssMiB <= 512;
  const timeRelaxedMemory = timeSec <= 1.6 && rssMiB <= 576;
  const memoryRelaxedTime = rssMiB <= 464 && timeSec <= 3.0;
  const outer = timeSec <= 3.0 && rssMiB <= 576;
  return {
    pass: outer && (strict || timeRelaxedMemory || memoryRelaxedTime),
    combo: strict ? 'strict-2400ms-512MiB' : timeRelaxedMemory ? 'time-relax-1600ms-576MiB' : memoryRelaxedTime ? 'memory-relax-464MiB-3000ms' : 'none',
    limits: { timeStrictSec: 2.4, rssStrictMiB: 512, timeOuterSec: 3.0, rssOuterMiB: 576 },
  };
}

const PLAN = [
  { docId: 'FEAT-SINGLE-01', samples: 5 },
  { docId: 'FEAT-TINY-4K', samples: 5 },
  { docId: 'BATCH-003', samples: 5 },
  { docId: 'BATCH-026', samples: 5 },
  { docId: 'FEAT-MIXED-LARGE', samples: 5 },
  { docId: 'FEAT-SKEW-ROWS-420X2', samples: 5 },
  { docId: 'FEAT-SKEW-ROWS-420X3', samples: 5 },
  { docId: 'FEAT-SKEW-COLS-2X260', samples: 5 },
  { docId: 'FEAT-SKEW-COLS-2X320', samples: 5 },
  { docId: 'BATCH-002', samples: 5 },
];

async function measureSample(base, executablePath, libraryPath, docId) {
  const browserServer = await chromium.launchServer({
    executablePath,
    headless: true,
    args: ['--no-sandbox', '--disable-setuid-sandbox', '--disable-dev-shm-usage', '--disable-gpu', '--enable-precise-memory-info'],
    env: { ...process.env, LD_LIBRARY_PATH: `${libraryPath}:${process.env.LD_LIBRARY_PATH ?? ''}` },
  });
  const sampler = new PeakSampler(browserServer.process().pid);
  sampler.start();
  const browser = await chromium.connect(browserServer.wsEndpoint());
  const pageErrors = [];
  try {
    const context = await browser.newContext({ viewport: { width: 1280, height: 800 }, deviceScaleFactor: 1 });
    const page = await context.newPage();
    page.on('pageerror', (error) => pageErrors.push(String(error)));
    await page.goto(`${base}/#/doc/${encodeURIComponent(docId)}`, { waitUntil: 'commit', timeout: 30000 });
    await page.waitForFunction(
      (id) => document.documentElement.dataset.firstReadable === id,
      docId,
      { timeout: 30000, polling: 50 },
    );
    const firstReadableMs = await page.evaluate(() => window.__firstReadableMs ?? null);
    await sleep(180);
    const memory = sampler.peak();
    return { firstReadableMs: Number(firstReadableMs), ...memory, pageErrors };
  } finally {
    await browser.close().catch(() => {});
    await browserServer.close().catch(() => {});
    sampler.stop();
  }
}

async function main() {
  const executablePath = resolveChromium();
  const libraryPath = resolveLibraryPath();
  const server = await startServer();
  const base = `http://127.0.0.1:${server.port}`;
  console.log(`[perf-matrix] server ${base}; chromium ${executablePath}; lib=${libraryPath || 'system'}`);
  const rows = [];
  let failed = false;
  try {
    for (const plan of PLAN) {
      const meta = docById.get(plan.docId);
      if (!meta) throw new Error(`missing manifest doc ${plan.docId}`);
      const samples = [];
      for (let index = 0; index < plan.samples; index += 1) {
        const sample = await measureSample(base, executablePath, libraryPath, plan.docId);
        samples.push(sample);
        process.stdout.write(`  ${plan.docId} sample ${index + 1}/${plan.samples}: ${sample.firstReadableMs.toFixed(1)}ms renderer=${sample.rendererMiB}MiB\n`);
      }
      const timings = samples.map((sample) => sample.firstReadableMs);
      const p95 = Number(percentile95(timings).toFixed(2));
      const peakRenderer = Math.max(...samples.map((sample) => sample.rendererMiB));
      const peakTree = Math.max(...samples.map((sample) => sample.treeMiB));
      const band = meta.band;
      const verdict = evaluateBand(band, p95, peakRenderer);
      const pageErrors = samples.flatMap((sample) => sample.pageErrors);
      const row = {
        docId: plan.docId,
        title: meta.title,
        bytes: meta.bytes,
        band,
        gridRows: meta.gridRows,
        gridCols: meta.gridCols,
        units: meta.units,
        samples: plan.samples,
        timingsMs: timings.map((value) => Math.round(value * 100) / 100),
        p95Ms: p95,
        maxMs: Math.max(...timings),
        peakRendererRssMiB: peakRenderer,
        peakTreeRssMiB: peakTree,
        verdict,
        pageErrors,
      };
      rows.push(row);
      if (!verdict.pass || pageErrors.length > 0) failed = true;
      console.log(`[perf-matrix] ${plan.docId} [${band}] P95=${p95}ms max=${row.maxMs}ms renderer=${peakRenderer}MiB tree=${peakTree}MiB combo=${verdict.combo} pass=${verdict.pass}`);
    }
    const report = {
      generatedAt: new Date().toISOString(),
      methodology: 'Fresh Chromium server per sample; first readable timestamp from page performance clock; peak renderer VmRSS from /proc tree sampled at 50ms.',
      passed: !failed && rows.every((row) => row.verdict.pass && row.pageErrors.length === 0),
      rows,
    };
    fs.writeFileSync(path.join(REPORTS, 'performance-matrix.json'), `${JSON.stringify(report, null, 2)}\n`);
    console.log(`[perf-matrix] OVERALL passed=${report.passed}; report=reports/performance-matrix.json`);
    server.child.kill('SIGTERM');
    process.exit(report.passed ? 0 : 1);
  } catch (error) {
    server.child.kill('SIGTERM');
    fs.writeFileSync(path.join(REPORTS, 'performance-matrix.json'), `${JSON.stringify({ passed: false, fatalError: error instanceof Error ? error.stack : String(error) }, null, 2)}\n`);
    console.error('[perf-matrix] fatal', error);
    process.exit(1);
  }
}

main();
