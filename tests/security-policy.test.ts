import { describe, expect, it } from 'vitest';
import {
  evaluatePreviewDocument,
  normalizeSourceLink,
  type HostRegistry,
  type PreviewScopeDeclaration
} from '../src/domain/security';

const registry: HostRegistry = {
  schemaVersion: '1.0',
  updatedAt: '2026-12-12',
  hosts: [
    { host: 'allowed.example.org', institutionId: 'a', institutionName: '登记机构 A', schemes: ['https'] },
    { host: 'allowed-cn.example.cn', institutionId: 'b', institutionName: '登记机构 B', schemes: ['https'] }
  ]
};

const scope: PreviewScopeDeclaration = {
  resources: [
    { id: 'fig-1', kind: 'svg', declaredClassification: 'public', publicPath: '/assets/illustrations/fig-1.svg' },
    { id: 'internal-1', kind: 'entry', declaredClassification: 'internal', address: '/internal-preview/draft.html' },
    { id: 'map-1', kind: 'map', declaredClassification: 'debug', address: '/assets/app.js.map' }
  ]
};

describe('source link policy', () => {
  it('accepts canonical lowercase links to registered hosts and keeps href exact', () => {
    const url = 'https://allowed.example.org/rubbings/MOG-285/TJ-0001.html?view=full';
    const decision = normalizeSourceLink({ raw: url, declarations: [{ field: 'source_link', value: url }] }, registry);
    expect(decision.status).toBe('valid');
    expect(decision.safeForNavigation).toBe(true);
    expect(decision.href).toBe(url);
    expect(decision.registryEntry?.institutionId).toBe('a');
  });

  it('keeps the same shared link valid for many records without state leakage', () => {
    const shared = 'https://allowed-cn.example.cn/rubbings/shared/catalog.json';
    for (let index = 0; index < 50; index += 1) {
      const decision = normalizeSourceLink({ raw: shared }, registry);
      expect(decision.status).toBe('valid');
      expect(decision.href).toBe(shared);
    }
  });

  it.each([
    ['unregistered host', 'https://evil.example.net/rubbing/1'],
    ['protocol relative', '//allowed.example.org/rubbing/1'],
    ['uppercase scheme and host', 'HTTPS://ALLOWED.EXAMPLE.ORG/rubbing/1'],
    ['character entity in path', 'https://allowed.example.org/rubbings/&#x32;85'],
    ['numeric entity in query', 'https://allowed.example.org/rubbings/1?a=1&amp;b=2'],
    ['javascript protocol', 'javascript:alert(1)'],
    ['duplicate declarations', 'https://allowed.example.org/rubbings/1']
  ])('rejects %s', (_name, raw) => {
    const input = _name === 'duplicate declarations'
      ? { raw, duplicateDeclaration: true, declarations: [{ field: 'a', value: raw }, { field: 'b', value: raw }] }
      : { raw };
    const decision = normalizeSourceLink(input, registry);
    expect(decision.status).toBe('invalid');
    expect(decision.safeForNavigation).toBe(false);
    expect(decision.href).toBeNull();
  });

  it('treats null and blank source as missing rather than invalid', () => {
    expect(normalizeSourceLink({ raw: null }, registry).status).toBe('missing');
    expect(normalizeSourceLink({ raw: '   ' }, registry).status).toBe('missing');
  });
});

describe('preview decision policy', () => {
  it('distinguishes absent preview from restricted internal preview', () => {
    expect(evaluatePreviewDocument(null, scope).decision).toBe('absent');
    const restricted = evaluatePreviewDocument({
      documentId: 'p-1',
      scopeClassification: 'internal',
      title: '内部稿',
      html: '<script>alert(1)</script>',
      internalAddress: '/internal-preview/draft.html',
      resourceIds: ['internal-1']
    }, scope);
    expect(restricted.decision).toBe('restricted');
    expect(restricted.blocks).toHaveLength(0);
    expect(restricted.resourceIds).toEqual([]);
  });

  it('extracts only safe structured blocks and neutralizes attack signals', () => {
    const result = evaluatePreviewDocument({
      documentId: 'p-2',
      scopeClassification: 'public',
      title: '拓片说明',
      html: `
        <h4>拓片说明</h4>
        <p>安全说明文本</p>
        <figure><img src="/assets/illustrations/fig-1.svg" alt="示意" width="360" height="240"><figcaption>图注</figcaption></figure>
        <form><button type="submit">提交</button></form>
        <script>window.parent.document.write('x');</script>
        <img src="x" onerror="window.open('https://evil.example')">
      `,
      resourceIds: ['fig-1']
    }, scope);
    expect(result.decision).toBe('allowed');
    expect(result.publicVisible).toBe(true);
    expect(result.blocks.some((block) => block.type === 'figure' && block.src === '/assets/illustrations/fig-1.svg')).toBe(true);
    expect(JSON.stringify(result.blocks)).not.toContain('<script');
    expect(JSON.stringify(result.blocks)).not.toContain('onerror');
    expect(result.evidence.scriptTags).toBe(1);
    expect(result.evidence.formTags).toBe(1);
    expect(result.evidence.dangerousSignalTotal).toBeGreaterThan(0);
    expect(result.permissions.scriptExecution).toBe('denied-by-construction');
  });

  it('blocks figures whose src is outside the public scope', () => {
    const result = evaluatePreviewDocument({
      documentId: 'p-3',
      scopeClassification: 'public',
      title: '越界图',
      html: '<figure><img src="/internal-preview/draft.html"></figure><p>仅有越界图</p>',
      resourceIds: []
    }, scope);
    expect(result.blocks.some((block) => block.type === 'figure')).toBe(false);
    expect(result.decision).toBe('allowed');
  });
});
