import { defineConfig } from '@playwright/test';
import { resolve } from 'node:path';

// No-sudo WSL environment: inject user-space Chromium runtime libraries.
const bundledLibDir = resolve(process.cwd(), '.browser-libs/root/usr/lib/x86_64-linux-gnu');
const libraryPath = [bundledLibDir, process.env.LD_LIBRARY_PATH ?? ''].filter(Boolean).join(':');

export default defineConfig({
  testDir: './e2e',
  timeout: 60_000,
  fullyParallel: false,
  workers: 1,
  reporter: [['list']],
  use: {
    baseURL: 'http://127.0.0.1:8734',
    viewport: { width: 1280, height: 800 },
    launchOptions: {
      env: { ...process.env, LD_LIBRARY_PATH: libraryPath }
    }
  },
  webServer: {
    command: 'python3 -m http.server 8734 --directory dist --bind 127.0.0.1',
    url: 'http://127.0.0.1:8734/',
    reuseExistingServer: false,
    timeout: 20_000
  }
});
