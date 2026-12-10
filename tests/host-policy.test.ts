import { describe, expect, it } from 'vitest';
import { decideIconHost, isSafeLinkHref, normalizeWhitelistHosts } from '../src/core/host-policy.js';

const hosts = ['icon.survey-field.example', 'assets.collab-map.example', 'icons.geoinfo.example'];

describe('图标主机精确白名单', () => {
  it('白名单主机（含大小写归一、默认端口、协议相对）显示', () => {
    expect(decideIconHost('https://icon.survey-field.example/a.svg', hosts).decision).toBe('show');
    expect(decideIconHost('https://assets.collab-map.example/i/b.png', hosts).decision).toBe('show');
    expect(decideIconHost('https://icons.geoinfo.example/m/c.svg', hosts).decision).toBe('show');
    expect(decideIconHost('HTTPS://ICON.SURVEY-FIELD.EXAMPLE/d.svg', hosts).decision).toBe('show');
    expect(decideIconHost('//icon.survey-field.example/e.svg', hosts).decision).toBe('show');
    expect(decideIconHost('http://icon.survey-field.example:80/o.png', hosts).decision).toBe('show');
    expect(decideIconHost('https://icon.survey-field.example:443/p.png', hosts).decision).toBe('show');
  });

  it.each([
    'https://icon.survey-field.example.evil.com/f.png',
    'https://icon-survey-field.example/g.png',
    'https://iconsurveyfield.example/h.png',
    'https://icon.survey-field.example.com/i.png',
    'https://icon.survey-field.examples/j.png',
    'https://survey-field.example/k.png',
    'https://a.icon.survey-field.example/l.png',
    'https://icon.survey-field.example:8443/m.png',
    'https://icon.survey-field.example:8080/n.png',
    'https://icon.survey-field.example:9443/x.png',
    'https://user@icon.survey-field.example/q.png',
    'https://user:pass@icon.survey-field.example/r.png',
    'https://icon.survey-field.example@evil.example/s.png',
    'https://icon.survey-field.example./t.png',
    'https://icons.unknown-annotator.net/u.png',
    'https://tracker.external-cdn.test/v.gif',
    'javascript:alert(1)',
    'data:image/svg+xml;base64,PHN2Zy',
    'not-a-url',
    '',
  ])('白名单外/畸形地址一律占位：%s', (url) => {
    const decision = decideIconHost(url, hosts);
    expect(decision.decision).toBe('placeholder');
  });

  it('集合形式白名单与数组等价', () => {
    const set = normalizeWhitelistHosts(['Icon.Survey-Field.Example', ' ']);
    expect(decideIconHost('https://icon.survey-field.example/x', set).decision).toBe('show');
  });

  it('链接 href 拒绝脚本协议，允许 http(s)/mailto/相对路径', () => {
    expect(isSafeLinkHref('https://example.com/a')).toBe(true);
    expect(isSafeLinkHref('mailto:qa@example.com')).toBe(true);
    expect(isSafeLinkHref('/maps/1')).toBe(true);
    expect(isSafeLinkHref('./a')).toBe(true);
    expect(isSafeLinkHref('#anchor')).toBe(true);
    expect(isSafeLinkHref('javascript:alert(1)')).toBe(false);
    expect(isSafeLinkHref('  JaVaScRiPt:alert(1)')).toBe(false);
    expect(isSafeLinkHref('data:text/html,<script>')).toBe(false);
    expect(isSafeLinkHref('//evil.example/x')).toBe(false);
  });
});
