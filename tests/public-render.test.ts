// @vitest-environment jsdom
import { describe, expect, it } from 'vitest';
import { renderAnnotationCard } from '../src/public/render';
import type { AnnotationEntry } from '../src/core/types';

function entry(overrides: Partial<AnnotationEntry> = {}): AnnotationEntry {
  return {
    annotationId: 'GSB-MB-TEST',
    sourceId: 'GSB-MB-TEST',
    location: '第 03 窟 / 北壁 / 第 007 处',
    lesionType: '起甲',
    description: '第一段原文，保留标点。\n\n引用记录原文，保留“引号”。\n\n第三段原文。',
    blockTypes: ['paragraph', 'blockquote', 'paragraph'],
    sources: [
      { url: 'https://assets.mural-archive.example/a.jpg', label: '斜射光来源' },
      { url: 'https://assets.mural-archive.example/b.jpg', label: '红外来源' },
    ],
    sourceStatus: 'accepted',
    reviewerSignature: '复核人：测试',
    published: true,
    declaredEmpty: false,
    declaredSingleSource: false,
    duplicateControls: false,
    nestedStructure: false,
    ...overrides,
  };
}

describe('公开成果呈现', () => {
  it('保留段落、引用块与来源条目列表', () => {
    const result = renderAnnotationCard(entry());
    const description = result.descriptionElement;
    expect(description.querySelectorAll('p[data-block-type="paragraph"]')).toHaveLength(2);
    expect(description.querySelectorAll('blockquote[data-block-type="blockquote"]')).toHaveLength(1);
    expect(description.textContent).toContain('第一段原文，保留标点。');
    expect(description.textContent).toContain('引用记录原文，保留“引号”。');
    expect(result.sourceList?.querySelectorAll('li')).toHaveLength(2);
    expect(result.card.querySelector('[data-field="reviewerSignature"]')?.textContent).toBe('复核人：测试');
  });

  it('空文本仍保留注记卡片，单来源不扩展也不丢弃', () => {
    const result = renderAnnotationCard(
      entry({
        description: '',
        blockTypes: [],
        sources: [{ url: 'https://assets.mural-archive.example/only.jpg', label: '唯一来源' }],
      }),
    );
    expect(result.descriptionElement.dataset.empty).toBe('true');
    expect(result.descriptionElement.textContent).toBe('');
    expect(result.sourceList?.querySelectorAll('li')).toHaveLength(1);
  });
});
