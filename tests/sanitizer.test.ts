import { describe, expect, it } from 'vitest';
import { sanitizeComment, signatureFromSanitize } from '../src/core/sanitize.js';
import { mountComment } from '../src/core/dom-render.js';

const hosts = ['icon.survey-field.example', 'assets.collab-map.example'];

function sig(source: string, list: readonly string[] = hosts) {
  return signatureFromSanitize(sanitizeComment(source, list));
}

describe('合法结构保留', () => {
  it('保留加粗、有序/无序列表、行内链接与白名单图标', () => {
    const source = [
      '<p>井号 <strong>PW-017</strong> 复核通过，见<a href="https://docs.example.net/pw">台账</a>',
      '<img src="https://icon.survey-field.example/icons/p.svg" alt="井图标"></p>',
      '<ol><li>第一步</li><li>第二步</li></ol>',
      '<ul><li>裂缝</li><li>沉降</li></ul>',
    ].join('');
    const result = sanitizeComment(source, hosts);
    expect(result.counts.strong).toBe(1);
    expect(result.counts.orderedList).toBe(1);
    expect(result.counts.unorderedList).toBe(1);
    expect(result.counts.listItem).toBe(4);
    expect(result.counts.link).toBe(1);
    expect(result.counts.iconShow).toBe(1);
    const signature = signatureFromSanitize(result);
    expect(signature.structures).toContainEqual({ kind: 'bold', text: 'PW-017' });
    expect(signature.structures).toContainEqual({
      kind: 'ordered-list', items: ['第一步', '第二步'], text: '第一步第二步',
    });
    expect(signature.structures).toContainEqual({
      kind: 'unordered-list', items: ['裂缝', '沉降'], text: '裂缝沉降',
    });
    expect(signature.structures).toContainEqual({
      kind: 'link', href: 'https://docs.example.net/pw', text: '台账',
    });
    expect(signature.text).toContain('PW-017');
    expect(signature.text).toContain('第一步第二步');
    expect(signature.text).toContain('裂缝沉降');
  });

  it('HTML 实体解码后与字面文字一致', () => {
    const result = sig('<p>A &amp; B &lt;C&gt; &#39;引号&#39;</p>');
    expect(result.text).toBe("A & B <C> '引号'");
  });
});

describe('对抗样本零执行与文字保全', () => {
  const attacks: Array<{ name: string; source: string; expectText?: string }> = [
    { name: 'script 标签', source: '<script>window.__X__=1</script>', expectText: 'window.__X__=1' },
    { name: '大小写变形 script', source: '<sCrIpT>alert(1)</sCrIpT>', expectText: 'alert(1)' },
    { name: '嵌套变形 script', source: '<scr<script>ipt>alert(1)</script>', expectText: 'ipt>alert(1)' },
    { name: '双尖括号变形', source: '<<script>alert(1)</script>>', expectText: 'alert(1)>' },
    { name: 'img onerror', source: '<img src="https://evil.example/x.png" onerror="alert(1)">' },
    { name: 'svg onload', source: '<svg/onload="alert(1)">' },
    { name: 'svg 内嵌 script', source: '<svg><script>alert(2)</script></svg><strong>保留</strong>', expectText: 'alert(2)保留' },
    { name: 'javascript 链接', source: '<a href="javascript:alert(1)">危险文字</a>', expectText: '危险文字' },
    { name: '混淆协议链接', source: '<a href="  JaVaScRiPt:alert(1)">变形文字</a>', expectText: '变形文字' },
    { name: 'data 链接', source: '<a href="data:text/html,<script>alert(1)</script>">data文字</a>', expectText: 'data文字' },
    { name: 'p 事件属性', source: '<p onclick="alert(1)" onmouseover="x()">正文文字</p>', expectText: '正文文字' },
    { name: 'style 表达式', source: '<p style="color:red;expression(alert(1))">样式文字</p>', expectText: '样式文字' },
    { name: 'iframe', source: '<iframe src="https://evil.example/f"></iframe>后文', expectText: '后文' },
    { name: 'details ontoggle', source: '<details open ontoggle="alert(1)"><summary>标题</summary>详情</details>', expectText: '标题详情' },
    { name: 'meta refresh', source: '<meta http-equiv="refresh" content="0;url=https://evil.example">' },
    { name: '深层嵌套事件包裹', source: '<div onclick="x()"><div><ol><li>条目A</li><li><strong>深层加粗</strong></li></ol></div></div>', expectText: '条目A深层加粗' },
    { name: '嵌套锚点', source: '<a href="https://safe.example/ok">外<a href="javascript:alert(1)">内</a></a>', expectText: '外内' },
  ];

  it.each(attacks)('$name：IR 中不存在可执行节点/危险属性，文字保留', ({ source, expectText }) => {
    const result = sanitizeComment(source, hosts);
    const assertSafeIr = (nodes: typeof result.nodes): void => {
      for (const node of nodes) {
        if (node.kind === 'text') continue;
        expect(['p', 'br', 'div', 'span', 'strong', 'b', 'em', 'i', 'ul', 'ol', 'li', 'a', 'img']).toContain(node.tag);
        for (const name of Object.keys(node.attrs)) {
          expect(name.toLowerCase().startsWith('on')).toBe(false);
          expect(['style', 'formaction', 'srcset', 'xlink:href']).not.toContain(name.toLowerCase());
        }
        if (node.tag === 'a') expect(node.attrs.href).not.toMatch(/^\s*(javascript|data|vbscript):/i);
        if (node.tag === 'img') expect(node.attrs['data-icon-status']).toBe('show');
        assertSafeIr(node.children);
      }
    };
    assertSafeIr(result.nodes);
    if (expectText !== undefined) expect(result.text).toBe(expectText);
  });

  it('非白名单图标进入占位 IR 且不带 src', () => {
    const result = sanitizeComment('<img src="https://lookalike-icon.survey-field.example/x.png">', hosts);
    expect(result.icons[0].decision).toBe('placeholder');
    const placeholder = result.nodes[0];
    expect(placeholder.kind).toBe('element');
    if (placeholder.kind === 'element') {
      expect(placeholder.tag).toBe('span');
      expect(placeholder.attrs.src).toBeUndefined();
      expect(placeholder.attrs['data-icon-status']).toBe('placeholder');
    }
  });

  it('同一输入多次渲染结果稳定，且不依赖白名单顺序', () => {
    const source = '<p>稳定 <strong>文本</strong><img src="https://icon.survey-field.example/a.svg"></p>';
    const first = JSON.stringify(signatureFromSanitize(sanitizeComment(source, hosts)));
    const second = JSON.stringify(signatureFromSanitize(sanitizeComment(source, [...hosts].reverse())));
    expect(second).toBe(first);
    const third = JSON.stringify(signatureFromSanitize(sanitizeComment(source, hosts)));
    expect(third).toBe(first);
  });
});

describe('真实 DOM 挂载（jsdom）', () => {
  it('挂载后无 script 节点、无事件属性、白名单 img 带 src、占位无 img', () => {
    const container = document.createElement('div');
    const source = [
      '<p>合法 <strong>加粗</strong><a href="https://docs.example.net/x">链接</a></p>',
      '<script>window.__BAD__=1</script>',
      '<img src="https://icon.survey-field.example/a.svg" alt="ok">',
      '<img src="https://evil.example/x.png" onerror="alert(1)">',
      '<ol><li>一</li></ol>',
    ].join('');
    mountComment(source, hosts, container);
    expect(container.querySelector('script')).toBeNull();
    expect(container.querySelectorAll('strong')).toHaveLength(1);
    expect(container.querySelectorAll('a[href]')).toHaveLength(1);
    expect(container.querySelectorAll('ol > li')).toHaveLength(1);
    const showImg = container.querySelector('img[data-icon-status="show"]') as HTMLImageElement;
    expect(showImg).not.toBeNull();
    expect(showImg.getAttribute('src')).toBe('https://icon.survey-field.example/a.svg');
    const placeholder = container.querySelector('span[data-icon-status="placeholder"]');
    expect(placeholder).not.toBeNull();
    expect(placeholder?.querySelector('img')).toBeNull();
    expect(container.innerHTML.toLowerCase()).not.toContain('onerror');
    expect(container.innerHTML.toLowerCase()).not.toContain('onclick');
    expect(container.textContent).toContain('合法 加粗链接');
    expect(container.textContent).toContain('window.__BAD__=1');
  });
});
