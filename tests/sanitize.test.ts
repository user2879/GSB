import createDOMPurify from 'dompurify';
import { JSDOM } from 'jsdom';
import { beforeEach, describe, expect, it } from 'vitest';
import { sanitizeFragment } from '../src/core/sanitize';
import type { SanitizeOptions } from '../src/core/types';

const base = 'https://scorebook.test/';
const allowedHosts = ['downloads.example.test', 'media.example.test'];
let documentRef: Document;
let purifier: ReturnType<typeof createDOMPurify>;
let options: SanitizeOptions;

function clean(html: string, id = 'SP-0001', portable = true) {
  return sanitizeFragment(html, documentRef, purifier, { ...options, fragmentId: id, portable });
}

beforeEach(() => {
  const dom = new JSDOM('<!doctype html><html><body></body></html>', { url: base });
  documentRef = dom.window.document;
  purifier = createDOMPurify(dom.window as never);
  options = {
    baseHref: base,
    allowedHosts,
    fragmentId: 'SP-0001',
    portable: true,
    namespaceIds: true,
  };
});

describe('fragment sanitation', () => {
  it('keeps captions, voice emphasis, inline links and attachment ownership', () => {
    const html = `
      <section>
        <p><span class="voice" data-voice="女高音">女高音</span><strong>抬起旋律</strong><mark>轻声</mark></p>
        <figure><svg viewBox="0 0 100 30" width="100" height="30"><path d="M0 15 H100" stroke="#333" /></svg>
          <figcaption>第二分团 · <a href="https://downloads.example.test/program" target="_blank">节目单</a></figcaption>
        </figure>
        <a data-attachment-id="a1" href="media/audio/b01.wav" download="范唱.wav" target="_self">范唱音频（女高音）</a>
      </section>`;
    const result = clean(html);
    expect(result.accepted).toBe(true);
    expect(result.visibleText).toContain('抬起旋律');
    expect(result.visibleText).toContain('节目单');
    expect(result.caption).toContain('第二分团');
    expect(result.voices).toEqual(['女高音']);
    expect(result.attachments).toHaveLength(1);
    expect(result.attachments[0].targetKey).toBe('same:/media/audio/b01.wav');
    expect(result.html).toContain('href="/media/audio/b01.wav"');
    expect(result.html).toContain('download="范唱.wav"');
    expect(result.attachments[0].displayName).toBe('范唱音频（女高音）');
  });

  it('honours first-wins duplicate href, download and target declarations', () => {
    const result = clean(
      `<a data-attachment-id="a1" href="/media/audio/good.wav" href="https://evil.example/bad.wav" download="good.wav" download="bad.exe" target="_blank" target="_self">范唱下载</a>`,
    );
    expect(result.accepted).toBe(true);
    expect(result.attachments[0].targetKey).toBe('same:/media/audio/good.wav');
    expect(result.html).toContain('download="good.wav"');
    expect(result.html).toContain('target="_blank"');
    expect(result.html).not.toContain('evil.example');
  });

  it('accepts protocol-relative and inline audio targets without loading them', () => {
    const protocol = clean(
      `<a data-attachment-id="p1" href="//downloads.example.test/b02.mp3" download>远端范唱</a>`,
    );
    expect(protocol.accepted).toBe(true);
    expect(protocol.attachments[0].targetKey).toBe('external:https://downloads.example.test/b02.mp3');
    expect(protocol.html).toContain('href="//downloads.example.test/b02.mp3"');

    const inline = clean(
      `<audio data-attachment-id="i1" controls src="data:audio/wav;base64,UklGRg==" aria-label="内嵌范唱"></audio>`,
    );
    expect(inline.accepted).toBe(true);
    expect(inline.attachments[0].kind).toBe('audio');
    expect(inline.attachments[0].targetKey).toMatch(/^data:audio\/wav;/);
  });

  it.each([
    ['script', `<p>前</p><script>window.__pwned=1</script><p>后</p>`],
    ['event-handler', `<p onclick="window.__pwned=1">图注</p>`],
    ['external-host', `<img src="https://evil.example/pixel.png" alt="图" />`],
    ['external-host', `<a href="https://evil.example/score">谱例</a>`],
    ['outside-navigation', `<a href="#missing">跳到不存在的位置</a>`],
    ['outside-navigation', `<a data-attachment href="/share/" download>范唱</a>`],
    ['unsafe-embed', `<iframe srcdoc="<script>alert(1)</script>"></iframe>`],
    ['unsafe-style', `<p style="background-image:url(https://evil.example/a.png)">图注</p>`],
    ['unsafe-embed', `<svg><foreignObject><div>嵌入</div></foreignObject></svg>`],
    ['external-host', `<svg><image href="https://evil.example/a.png" /></svg>`],
  ])('rejects %s content: %s', (code, html) => {
    const result = clean(html);
    expect(result.accepted).toBe(false);
    expect(result.code).toBe(code);
    expect(result.html).toBe('');
  });

  it('accepts empty and inline-graphic-only fragments', () => {
    const empty = clean('<!-- 空片段，仅保留谱务备注 -->');
    expect(empty.accepted).toBe(true);
    expect(empty.visibleText).toBe('');

    const graphic = clean(
      '<figure><svg viewBox="0 0 120 40" width="120" height="40" aria-label="声部分隔示意"><line x1="0" y1="20" x2="120" y2="20" stroke="#333" /></svg></figure>',
    );
    expect(graphic.accepted).toBe(true);
    expect(graphic.visibleText).toBe('');
  });

  it('leaves escaped share parameters as literal text', () => {
    const result = clean(
      `<p>共享参数：&lt;script&gt;window.__pwned=1&lt;/script&gt; · &lt;iframe src="https://evil.example"&gt;&lt;/iframe&gt;</p>`,
    );
    expect(result.accepted).toBe(true);
    expect(result.visibleText).toBe('共享参数：<script>window.__pwned=1</script> · <iframe src="https://evil.example"></iframe>');
    expect(result.html).not.toContain('<script>');
  });

  it('does not trust fragment-supplied attachment metadata outside a real entry', () => {
    const result = clean(
      '<p data-attachment data-attachment-id="SP-0001-a1" data-attachment-target="spoofed">图注</p>' +
        '<a data-attachment-id="real" href="media/audio/b01.wav" download>范唱</a>',
    );
    expect(result.accepted).toBe(true);
    expect(result.attachments).toHaveLength(1);
    expect(result.attachments[0].id).toBe('real');
    expect(result.html).not.toContain('spoofed');
    expect(result.html).not.toMatch(/<p[^>]*data-attachment/);
  });

  it('namespaces fragment ids and rewrites only existing internal anchors', () => {
    const result = clean('<p id="note">注</p><a href="#note">看注</a>');
    expect(result.accepted).toBe(true);
    expect(result.html).toContain('id="f-SP-0001-n-1"');
    expect(result.html).toContain('href="#f-SP-0001-n-1"');
  });
});
