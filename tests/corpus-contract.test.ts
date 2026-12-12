import { describe, expect, it } from 'vitest';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { normalizeSourceLink, evaluatePreviewDocument, type HostRegistry, type PreviewScopeDeclaration } from '../src/domain/security';

const root = resolve(__dirname, '..');
const registry = JSON.parse(readFileSync(resolve(root, 'data/host-allowlist.json'), 'utf8')) as HostRegistry;
const scope = JSON.parse(readFileSync(resolve(root, 'data/preview-scope.json'), 'utf8')) as PreviewScopeDeclaration;
const records = readFileSync(resolve(root, 'data/inscriptions.source.jsonl'), 'utf8').trim().split('\n').map((line) => JSON.parse(line));

describe('generated corpus contract', () => {
  it('contains 300 to 700 fragments and each source line is 0.5 KiB to 16 KiB', () => {
    expect(records.length).toBeGreaterThanOrEqual(300);
    expect(records.length).toBeLessThanOrEqual(700);
    for (const record of records) {
      const bytes = Buffer.byteLength(JSON.stringify(record), 'utf8');
      expect(bytes).toBeGreaterThanOrEqual(512);
      expect(bytes).toBeLessThanOrEqual(16384);
    }
  });

  it('matches every declared source and preview truth decision', () => {
    const mismatches: string[] = [];
    const previewLabels = { absent: 0, allowed: 0, restricted: 0 } as Record<string, number>;
    for (const record of records) {
      const source = normalizeSourceLink(record.source, registry);
      const preview = evaluatePreviewDocument(record.preview, scope);
      previewLabels[preview.decision] += 1;
      if (source.status !== record.expected.sourceStatus) mismatches.push(`${record.id}:source ${source.status}!=${record.expected.sourceStatus}`);
      if (preview.decision !== record.expected.previewDecision) mismatches.push(`${record.id}:preview ${preview.decision}!=${record.expected.previewDecision}`);
      for (const code of record.expected.sourceReasonCodes ?? []) {
        if (!source.reasonCodes.includes(code)) mismatches.push(`${record.id}:source-reason ${code}`);
      }
      for (const code of record.expected.previewReasonCodes ?? []) {
        if (!preview.reasonCodes.includes(code)) mismatches.push(`${record.id}:preview-reason ${code}`);
      }
    }
    expect(mismatches).toEqual([]);
    expect(previewLabels.absent).toBeGreaterThan(40);
    expect(previewLabels.restricted).toBeGreaterThan(40);
    expect(previewLabels.allowed).toBeGreaterThan(300);
  });
});
