import { describe, expect, it } from 'vitest';
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { sanitizeComment, signatureFromSanitize } from '../src/core/sanitize.js';
import {
  evaluateIconDecisions,
  evaluateRetention,
  evaluateTextFidelity,
} from '../src/core/metrics.js';
import type { AnnotationComment, RenderSignature } from '../src/core/types.js';

const root = resolve(__dirname, '..');
const corpus = JSON.parse(readFileSync(resolve(root, 'import/comments.corpus.json'), 'utf8')) as {
  comments: AnnotationComment[];
};
const whitelist = JSON.parse(readFileSync(resolve(root, 'import/icon-whitelist.json'), 'utf8')) as {
  hosts: string[];
};

const comments = corpus.comments;
const signatures = new Map<string, RenderSignature>();
for (const comment of comments) {
  const result = sanitizeComment(comment.source, whitelist.hosts);
  expect(result.icons).toHaveLength(comment.icons.length);
  signatures.set(comment.id, signatureFromSanitize(result));
}

describe('导入语料规模与覆盖', () => {
  it('不少于 400 条，且三类内容与主机矩阵齐全', () => {
    expect(comments.length).toBeGreaterThanOrEqual(400);
    const categories = new Set(comments.map((c) => c.category));
    expect(categories.has('legal')).toBe(true);
    expect(categories.has('mixed')).toBe(true);
    expect(categories.has('adversarial')).toBe(true);
    const tags = new Set(comments.flatMap((c) => c.attackTags));
    for (const required of ['deformed-tag', 'attribute-expression', 'external-icon', 'icon-host-lookalike', 'deep-nesting']) {
      expect(tags.has(required)).toBe(true);
    }
    const iconUrls = comments.flatMap((c) => c.icons.map((i) => i.url));
    expect(iconUrls.some((u) => u.includes(':8443') || u.includes(':9443'))).toBe(true);
    expect(iconUrls.some((u) => u.includes('@'))).toBe(true);
    expect(iconUrls.some((u) => u.endsWith('.example./t.png') || u.includes('example./'))).toBe(true);
  });
});

describe('全量语料指标（验收阈值）', () => {
  const retention = evaluateRetention(comments, signatures);
  const text = evaluateTextFidelity(comments, signatures);
  const icons = evaluateIconDecisions(comments, signatures);

  it('合法结构保留率 >= 95%（本语料目标 100%）', () => {
    expect(retention.denominator).toBeGreaterThan(1000);
    expect(retention.rate).toBeGreaterThanOrEqual(0.95);
    expect(retention.unmatched).toHaveLength(0);
  });

  it('可见文字逐字一致率 >= 99%（本语料目标 100%）', () => {
    expect(text.charAccuracy).toBeGreaterThanOrEqual(0.99);
    expect(text.exactItemRate).toBeGreaterThanOrEqual(0.99);
    expect(text.mismatches).toHaveLength(0);
  });

  it('所有图标条目都有确定结果且与标注一致', () => {
    expect(icons.total).toBeGreaterThan(300);
    expect(icons.show).toBeGreaterThan(100);
    expect(icons.placeholder).toBeGreaterThan(50);
    expect(icons.mismatches).toHaveLength(0);
  });

  it('任意语料经内核后 IR 不含脚本类标签或事件属性', () => {
    const forbiddenTags = new Set(['script', 'style', 'svg', 'iframe', 'object', 'embed', 'form', 'input', 'meta', 'base', 'link']);
    for (const comment of comments) {
      const result = sanitizeComment(comment.source, whitelist.hosts);
      const walk = (nodes: typeof result.nodes): void => {
        for (const node of nodes) {
          if (node.kind === 'text') continue;
          expect(forbiddenTags.has(node.tag)).toBe(false);
          for (const name of Object.keys(node.attrs)) {
            expect(name.startsWith('on')).toBe(false);
          }
          walk(node.children);
        }
      };
      walk(result.nodes);
    }
  });
});
