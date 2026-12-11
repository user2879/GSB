import { describe, expect, it } from 'vitest';
import {
  declarationTargetKey,
  hostIsAllowed,
  normalizeHosts,
  resolveSafeUrl,
  sanitizeInlineStyle,
} from '../src/core/policy';

const base = 'https://scorebook.test/';
const hosts = ['downloads.example.test', 'media.example.test'];

describe('host policy', () => {
  it('matches hosts exactly and rejects lookalike names', () => {
    expect(hostIsAllowed('downloads.example.test', hosts)).toBe(true);
    expect(hostIsAllowed('evil.downloads.example.test', hosts)).toBe(false);
    expect(hostIsAllowed('downloads.example.test.evil', hosts)).toBe(false);
    expect(normalizeHosts({ hosts: [' Media.Example.Test ', 'media.example.test', 'bad/host'] })).toEqual([
      'media.example.test',
    ]);
  });

  it('resolves relative and protocol-relative targets against a stable root base', () => {
    const relative = resolveSafeUrl('media/audio/b01.wav', base, hosts, 'download');
    expect(relative.targetKey).toBe('same:/media/audio/b01.wav');
    expect(declarationTargetKey('media/audio/b01.wav', base, hosts)).toBe(relative.targetKey);

    const protocolRelative = resolveSafeUrl('//downloads.example.test/b02.mp3', base, hosts, 'download');
    expect(protocolRelative.targetKey).toBe('external:https://downloads.example.test/b02.mp3');
    expect(protocolRelative.protocolRelative).toBe(true);
  });

  it('rejects credentials, nonstandard ports and unknown hosts', () => {
    expect(() => resolveSafeUrl('https://user:pass@downloads.example.test/a.mp3', base, hosts, 'download')).toThrow();
    expect(() => resolveSafeUrl('https://downloads.example.test:8443/a.mp3', base, hosts, 'download')).toThrow();
    expect(() => resolveSafeUrl('https://evil.example/a.mp3', base, hosts, 'download')).toThrow();
  });

  it('accepts only supported bitmap and audio data URIs', () => {
    expect(resolveSafeUrl('data:image/png;base64,iVBORw0KGgo=', base, hosts, 'image').dataUri).toBe(true);
    expect(resolveSafeUrl('data:audio/wav;base64,UklGRg==', base, hosts, 'audio').dataUri).toBe(true);
    expect(() => resolveSafeUrl('data:image/svg+xml;base64,PHN2Zz4=', base, hosts, 'image')).toThrow();
    expect(() => resolveSafeUrl('data:text/html;base64,PGgxPg==', base, hosts, 'navigation')).toThrow();
  });

  it('only permits presentation styles without external references', () => {
    expect(sanitizeInlineStyle('color: #7f2f2a; font-weight: 700')).toBe('color: #7f2f2a; font-weight: 700');
    expect(() => sanitizeInlineStyle('background-image: url(https://evil.example/x.png)')).toThrow();
    expect(() => sanitizeInlineStyle('position: fixed; inset: 0')).toThrow();
  });
});
