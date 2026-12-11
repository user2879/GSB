import { defineConfig, devices } from '@playwright/test';

const libraryPath = process.env.BROWSER_LIBS_PATH;
if (libraryPath) {
  process.env.LD_LIBRARY_PATH = process.env.LD_LIBRARY_PATH
    ? `${libraryPath}:${process.env.LD_LIBRARY_PATH}`
    : libraryPath;
}

export default defineConfig({
  testDir: './tests/e2e',
  timeout: 60_000,
  expect: { timeout: 15_000 },
  fullyParallel: false,
  workers: 1,
  reporter: [['list'], ['json', { outputFile: 'artifacts/playwright-report.json' }]],
  use: {
    baseURL: 'http://localhost:4173',
    trace: 'retain-on-failure',
  },
  projects: [
    { name: 'desktop', use: { ...devices['Desktop Chrome'], viewport: { width: 1280, height: 800 } } },
    { name: 'mobile', use: { ...devices['Desktop Chrome'], viewport: { width: 480, height: 900 } } },
  ],
  webServer: {
    command: 'node scripts/server.mjs',
    url: 'http://localhost:4173/data/standard/map.json',
    reuseExistingServer: true,
    timeout: 30_000,
  },
});
