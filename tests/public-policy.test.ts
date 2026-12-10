import { describe, expect, it } from 'vitest';
import { isPublicPathAllowed, resetPublicResourceStateForTest } from '../src/core/public-resources';

describe('public resource whitelist guard', () => {
  it('always permits bootstrap manifests', () => {
    resetPublicResourceStateForTest();
    expect(isPublicPathAllowed('data/manifest.json')).toBe(true);
    expect(isPublicPathAllowed('data/resource-whitelist.json')).toBe(true);
  });

  it('refuses arbitrary internal and external paths before a whitelist is loaded', () => {
    resetPublicResourceStateForTest();
    expect(isPublicPathAllowed('/home/zsl/feedback/uidfc5909d3-default-8/import/internal/debug-mapping.json')).toBe(false);
    expect(isPublicPathAllowed('internal/debug-mapping.json')).toBe(false);
    expect(isPublicPathAllowed('https://evil.example.net/payload.js')).toBe(false);
    expect(isPublicPathAllowed('data/../internal/source-directory-index.json')).toBe(false);
  });
});
