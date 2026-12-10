import { describe, expect, it } from 'vitest';
import { decideUrl } from '../src/core/host-policy.js';
import type { HostAllowlist } from '../src/core/types.js';

const allowlist: HostAllowlist = {
  imageHosts: ['assets.example.com', 'https://secure.example.net:8443'],
  linkHosts: ['links.example.org'],
  sameOriginImagePrefixes: ['media/'],
};

describe('exact host policy', () => {
  it('allows exact hosts and protocol defaults only', () => {
    expect(decideUrl('https://assets.example.com/a.png', 'image', allowlist, 'https://board.test/').allowed).toBe(true);
    expect(decideUrl('http://assets.example.com/a.png', 'image', allowlist, 'https://board.test/').allowed).toBe(true);
    expect(decideUrl('https://sub.assets.example.com/a.png', 'image', allowlist, 'https://board.test/').allowed).toBe(false);
    expect(decideUrl('https://assets.example.com.evil.test/a.png', 'image', allowlist, 'https://board.test/').allowed).toBe(false);
    expect(decideUrl('https://assets.example.com:444/a.png', 'image', allowlist, 'https://board.test/').allowed).toBe(false);
    expect(decideUrl('https://secure.example.net:8443/a.png', 'image', allowlist, 'https://board.test/').allowed).toBe(true);
  });

  it('rejects protocols, userinfo, fragments and lookalike hosts', () => {
    for (const value of [
      'javascript:alert(1)',
      'java\nscript:alert(1)',
      'data:image/svg+xml,<svg onload=alert(1)>',
      'vbscript:msgbox(1)',
      '//evil.example/a.png',
      'https://user@assets.example.com/a.png',
      'https://assets.example.com@evil.example/a.png',
      '#target',
    ]) {
      expect(decideUrl(value, 'image', allowlist, 'https://board.test/').allowed, value).toBe(false);
    }
  });

  it('allows only declared same-origin image prefixes and image extensions', () => {
    expect(decideUrl('media/gate.svg', 'image', allowlist, 'https://board.test/path/').allowed).toBe(true);
    expect(decideUrl('/media/nested/gate.png?x=1', 'image', allowlist, 'https://board.test/').allowed).toBe(true);
    expect(decideUrl('/internal-preview/debug.png', 'image', allowlist, 'https://board.test/').allowed).toBe(false);
    expect(decideUrl('media/notes.json', 'image', allowlist, 'https://board.test/').allowed).toBe(false);
  });

  it('keeps image and link host lists independent', () => {
    expect(decideUrl('https://links.example.org/ops', 'image', allowlist, 'https://board.test/').allowed).toBe(false);
    expect(decideUrl('https://assets.example.com/a.png', 'link', allowlist, 'https://board.test/').allowed).toBe(false);
    expect(decideUrl('https://links.example.org/ops', 'link', allowlist, 'https://board.test/').allowed).toBe(true);
  });
});
