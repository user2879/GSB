import { execFileSync } from 'node:child_process';
import { join, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { readFileSync, existsSync } from 'node:fs';

const ROOT = join(dirname(fileURLToPath(import.meta.url)), '..');
const npx = process.platform === 'win32' ? 'npx.cmd' : 'npx';

function run(args: string[], env: NodeJS.ProcessEnv = {}): void {
  console.log(`\n$ npx ${args.join(' ')}`);
  execFileSync(npx, args, {
    cwd: ROOT,
    stdio: 'inherit',
    env: { ...process.env, ...env },
  });
}

const scales = process.env.SCALES?.split(',').map((s) => s.trim()) ?? ['260', '440', '620'];
let baselineBytes = 0;

for (const scale of scales) {
  run(['tsx', 'scripts/build-public.ts'], { DATASET_SCALE: scale });
  const css = join(ROOT, 'dist-public', 'assets', 'public.css');
  if (existsSync(css) && scale === scales[0]) {
    baselineBytes = readFileSync(css).length;
  }
  run(['tsx', 'scripts/verify.ts'], {
    DATASET_SCALE: scale,
    BASELINE_BYTES: String(baselineBytes),
    BASE_URL: process.env.BASE_URL ?? 'http://127.0.0.1:4781',
  });
}
console.log('\n全部规模验收通过');
