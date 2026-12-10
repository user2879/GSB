import { describe, expect, it } from 'vitest';
import policyData from '../src/generated/policy.json';
import { validateRegistryTarget, validateSourceUrl, validateSourceValues } from '../src/core/host-policy';
import type { HostPolicy } from '../src/core/types';

const policy = policyData as HostPolicy;
const base = 'http://127.0.0.1:4173/';

describe('来源与登记入口主机策略', () => {
  it('接受同源登记入口并拒绝外部非白名单入口', () => {
    expect(validateRegistryTarget('/api/registry', base, policy).ok).toBe(true);
    expect(validateRegistryTarget('https://registry.internal.example/api', base, policy).ok).toBe(false);
    expect(validateRegistryTarget('javascript:alert(1)', base, policy).ok).toBe(false);
    expect(validateRegistryTarget('http://user:pass@127.0.0.1:4173/api', base, policy).ok).toBe(false);
  });

  it('只接受清单内 HTTPS 绝对影像来源', () => {
    expect(validateSourceUrl('https://assets.mural-archive.example/plates/a.jpg', policy).ok).toBe(true);
    expect(validateSourceUrl('media/plates/a.jpg', policy).ok).toBe(false);
    expect(validateSourceUrl('javascript:window.__sourceOpened=1', policy).ok).toBe(false);
    expect(validateSourceUrl('https:/assets.mural-archive.example/a.jpg', policy).ok).toBe(false);
    expect(validateSourceUrl('https://evil.example.net/a.jpg', policy).ok).toBe(false);
    expect(validateSourceUrl('https://assets.mural-archive.example@evil.example.net/a.jpg', policy).ok).toBe(false);
    expect(validateSourceUrl(' https://assets.mural-archive.example/a.jpg', policy).ok).toBe(false);
  });

  it('逐条报告所有不被接受的来源地址', () => {
    const errors = validateSourceValues(
      ['media/a.jpg', 'https://assets.mural-archive.example/b.jpg', 'https://evil.example.net/c.jpg'],
      policy,
    );
    expect(errors).toHaveLength(2);
    expect(errors[0]).toContain('第 1 个影像来源');
    expect(errors[1]).toContain('第 3 个影像来源');
  });
});
