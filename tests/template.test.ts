import { describe, expect, it } from 'vitest';
import { interpolateTemplate } from '../src/core/template.js';

describe('context-aware placeholder expansion', () => {
  it('escapes text values without creating markup', () => {
    const expanded = interpolateTemplate('<p>提示：{{note}}</p>', {
      note: '3.14" <img src=x onerror=alert(1)> & 已复核',
    });
    expect(expanded).toBe('<p>提示：3.14" &lt;img src=x onerror=alert(1)&gt; &amp; 已复核</p>');
  });

  it('escapes quotes, whitespace and angle brackets in attribute values', () => {
    const expanded = interpolateTemplate('<span title="{{note}}" data-open={{open}}>读数</span>', {
      note: '" data-injected="yes" <b>bad</b>',
      open: '1.25 onmouseover=alert(1)',
    });
    expect(expanded).toContain('title="&quot; data-injected=&quot;yes&quot; &lt;b&gt;bad&lt;/b&gt;"');
    expect(expanded).toContain('data-open=1.25&#32;onmouseover&#61;alert(1)');
  });

  it('resolves nested placeholders case-insensitively and stops cycles', () => {
    const expanded = interpolateTemplate('<p>{{outer}}</p>', {
      outer: '{{Middle}}',
      middle: '{{inner}}',
      inner: '联动提示',
    });
    expect(expanded).toBe('<p>联动提示</p>');

    const cyclic = interpolateTemplate('<p>{{a}}</p>', { a: '{{b}}', b: '{{a}}' });
    expect(cyclic).toContain('{{a}}');
  });

  it('leaves unknown placeholders literal and rejects prototype keys', () => {
    expect(interpolateTemplate('<p>{{missing}}</p>', {})).toBe('<p>{{missing}}</p>');
    const attack = JSON.parse('{"__proto__":"polluted"}') as Record<string, unknown>;
    expect(interpolateTemplate('<p>{{__proto__}}</p>', attack)).toBe('<p>{{__proto__}}</p>');
  });
});
