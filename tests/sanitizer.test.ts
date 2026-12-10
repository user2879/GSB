import { describe, expect, it } from 'vitest';
import { renderIR } from '../src/core/dom.js';
import { sanitizeConditionTemplate } from '../src/core/sanitize.js';
import { signatureFromDom, signatureFromIR } from '../src/core/signature.js';
import type { HostAllowlist, SanitizeResult } from '../src/core/types.js';

const allowlist: HostAllowlist = {
  imageHosts: ['assets.example.com'],
  linkHosts: ['links.example.org'],
  sameOriginImagePrefixes: ['media/'],
};

function sanitize(template: string, values: Record<string, unknown> = {}): SanitizeResult {
  return sanitizeConditionTemplate(template, values, {
    allowlist,
    baseUrl: 'https://board.test/path/',
  });
}

function mount(result: SanitizeResult): HTMLElement {
  const host = document.createElement('div');
  host.appendChild(renderIR(result.nodes, document));
  return host;
}

describe('safe structural rendering', () => {
  it('preserves lists, nested lists, emphasis and table cell ownership', () => {
    const result = sanitize(
      '<section><ul><li><strong>上游</strong><ol><li><em>复核</em></li><li>记录</li></ol></li></ul>' +
      '<table><caption>读数</caption><thead><tr><th>项目</th><th>值</th></tr></thead>' +
      '<tbody><tr><td rowspan="2">开度</td><td><mark>3.20</mark></td></tr><tr><td colspan="1">已核对</td></tr></tbody></table></section>',
    );
    expect(result.stats.lists).toBe(2);
    expect(result.stats.listItems).toBe(3);
    expect(result.stats.tables).toBe(1);
    expect(result.stats.tableCells).toBe(5);
    expect(result.stats.emphasis).toBeGreaterThanOrEqual(3);
    const host = mount(result);
    const cells = Array.from(host.querySelectorAll('td'));
    expect(cells[0]?.getAttribute('rowspan')).toBe('2');
    expect(cells[0]?.textContent).toBe('开度');
    expect(cells[1]?.querySelector('mark')?.textContent).toBe('3.20');
  });

  it('unwraps harmless unknown containers but drops executable/raw containers', () => {
    const result = sanitize(
      '<custom-box><p>保留文字</p></custom-box>' +
      '<script>window.bad=1</script><ScRiPt>window.bad=2</sCrIpT>' +
      '<style>@import url(//evil.test/a.css)</style>' +
      '<iframe srcdoc="<script>bad()</script>">框架</iframe>' +
      '<svg onload="bad()"><text>图形</text></svg>',
    );
    const host = mount(result);
    expect(host.textContent).toBe('保留文字');
    expect(host.querySelector('script, style, iframe, svg')).toBeNull();
  });

  it('removes event attributes, CSS and suspicious protocols', () => {
    const result = sanitize(
      '<p onclick="window.bad=1" style="background:url(https://evil.test/x)">提示</p>' +
      '<a href="javascript:window.bad=1" title="链接">异常协议</a>' +
      '<a href="https://evil.test/collect">清单外主机</a>' +
      '<img src="data:image/svg+xml,<svg onload=bad()>" onerror="bad()" alt="坏图">',
    );
    const host = mount(result);
    expect(host.querySelector('[onclick], [style], [onerror]')).toBeNull();
    expect(host.querySelector('a')?.hasAttribute('href')).toBe(false);
    expect(host.querySelector('img')).toBeNull();
    expect(host.textContent).toContain('异常协议');
    expect(host.textContent).toContain('清单外主机');
  });

  it('keeps only explicitly allowed image and link URLs', () => {
    const result = sanitize(
      '<img src="https://assets.example.com/a.png" alt="允许图片">' +
      '<img src="media/gate.svg" alt="本地允许图片">' +
      '<img src="https://evil.test/a.png" alt="拒绝图片">' +
      '<a href="https://links.example.org/ops">允许链接</a>' +
      '<a href="https://assets.example.com/ops">图片主机不可作链接</a>',
    );
    const host = mount(result);
    const images = Array.from(host.querySelectorAll('img'));
    expect(images.map((image) => image.getAttribute('src'))).toEqual([
      'https://assets.example.com/a.png',
      'media/gate.svg',
    ]);
    const links = Array.from(host.querySelectorAll('a'));
    expect(links[0]?.getAttribute('href')).toBe('https://links.example.org/ops');
    expect(links[1]?.hasAttribute('href')).toBe(false);
  });

  it('keeps the first duplicate attribute deterministically', () => {
    const first = sanitize('<span class="first" class="second" title="one" TITLE="two" data-x="1" data-x="2">重复属性</span>');
    const host = mount(first);
    const span = host.querySelector('span');
    expect(span?.getAttribute('class')).toBe('first');
    expect(span?.getAttribute('title')).toBe('one');
    expect(span?.getAttribute('data-x')).toBe('1');
    expect(span?.attributes).toHaveLength(3);
  });

  it('prevents placeholder values from creating attributes or elements', () => {
    const result = sanitize(
      '<span data-opening="{{opening}}" title="{{note}}">正文 {{note}}</span>',
      {
        opening: '3.14" data-injected="yes" onmouseover="window.bad=1',
        note: '<img src=x onerror=window.bad=1> & 已完成',
      },
    );
    const host = mount(result);
    const span = host.querySelector('span');
    expect(span?.getAttribute('data-opening')).toBe('3.14" data-injected="yes" onmouseover="window.bad=1');
    expect(span?.getAttribute('title')).toBe('<img src=x onerror=window.bad=1> & 已完成');
    expect(span?.querySelector('img')).toBeNull();
    expect(span?.attributes).toHaveLength(2);
    expect(span?.textContent).toBe('正文 <img src=x onerror=window.bad=1> & 已完成');
  });

  it('handles empty sources and a single text node without inventing content', () => {
    const empty = sanitize('');
    expect(empty.nodes).toHaveLength(0);
    expect(mount(empty).textContent).toBe('');

    const single = sanitize('只有一段文字，没有标签。');
    expect(single.nodes).toHaveLength(1);
    expect(single.nodes[0]?.kind).toBe('text');
    expect(mount(single).textContent).toBe('只有一段文字，没有标签。');
  });

  it('produces the same signature from IR and rendered DOM', () => {
    const result = sanitize('<div><p title="x"><strong>甲</strong>乙</p><ul><li>丙</li></ul></div>');
    expect(signatureFromDom(mount(result))).toEqual(signatureFromIR(result.nodes));
  });
});
