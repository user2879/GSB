import { defineConfig, devices } from '@playwright/test';
import { resolve } from 'node:path';

// 无 sudo 的 WSL 环境：把用户态解压的 Chromium 运行库注入浏览器进程。
const bundledLibDir = resolve(process.cwd(), '.browser-libs/root/usr/lib/x86_64-linux-gnu');
const libraryPath = [bundledLibDir, process.env.LD_LIBRARY_PATH ?? '']
  .filter(Boolean)
  .join(':');

export default defineConfig({
  testDir: './e2e',
  fullyParallel: false,
  workers: 1,
  forbidOnly: !!process.env.CI,
  retries: 0,
  reporter: [['list'], ['json', { outputFile: 'reports/playwright-results.json' }]],
  timeout: 120000,
  expect: { timeout: 15000 },
  use: {
    baseURL: 'http://127.0.0.1:4173',
    trace: 'retain-on-failure',
    screenshot: 'only-on-failure',
    video: 'off',
    launchOptions: {
      env: { ...process.env, LD_LIBRARY_PATH: libraryPath },
    },
  },
  webServer: {
    command: 'npm run preview',
    url: 'http://127.0.0.1:4173/',
    timeout: 60000,
    reuseExistingServer: true,
    stdout: 'pipe',
    stderr: 'pipe',
  },
  projects: [
    {
      name: 'chromium-real',
      use: { ...devices['Desktop Chrome'], channel: undefined },
    },
  ],
});
