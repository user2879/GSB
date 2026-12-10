/**
 * 语料指标审计（Node，使用与浏览器完全相同的渲染内核）：
 * 读取 import/comments.corpus.json + 白名单，逐条 sanitize 并对照标注核算：
 *  - 合法结构保留率（分母为 legalStructures 标注总数）
 *  - 可见文字逐字一致率（LCS 字符口径 + 逐条完全一致）
 *  - 图标 show/placeholder 二选一符合率
 * 输出 reports/corpus-metrics.json，并在低于验收阈值时以非零码退出。
 */
import { mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { sanitizeComment, signatureFromSanitize } from '../src/core/sanitize.js';
import {
  evaluateIconDecisions,
  evaluateRetention,
  evaluateTextFidelity,
} from '../src/core/metrics.js';
import type { AnnotationComment, RenderSignature } from '../src/core/types.js';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const corpus = JSON.parse(readFileSync(resolve(root, 'import/comments.corpus.json'), 'utf8')) as {
  comments: AnnotationComment[];
};
const whitelistFile = JSON.parse(readFileSync(resolve(root, 'import/icon-whitelist.json'), 'utf8')) as {
  hosts: string[];
};

const comments = corpus.comments;
const signatures = new Map<string, RenderSignature>();
const iconLedgerIssues: Array<{ id: string; expected: number; actual: number }> = [];

for (const comment of comments) {
  const result = sanitizeComment(comment.source, whitelistFile.hosts);
  signatures.set(comment.id, signatureFromSanitize(result));
  if (result.icons.length !== comment.icons.length) {
    iconLedgerIssues.push({ id: comment.id, expected: comment.icons.length, actual: result.icons.length });
  }
}

const retention = evaluateRetention(comments, signatures);
const text = evaluateTextFidelity(comments, signatures);
const icons = evaluateIconDecisions(comments, signatures);

const thresholds = {
  minComments: 400,
  minRetention: 0.95,
  minCharAccuracy: 0.99,
  minIconDecisionMatch: 1,
};
const iconMatchRate = icons.total === 0 ? 0 : (icons.total - icons.mismatches.length) / icons.total;
const passed =
  comments.length >= thresholds.minComments &&
  retention.rate >= thresholds.minRetention &&
  text.charAccuracy >= thresholds.minCharAccuracy &&
  iconMatchRate >= thresholds.minIconDecisionMatch &&
  iconLedgerIssues.length === 0;

const report = {
  generatedAt: new Date().toISOString(),
  tool: 'scripts/audit-corpus.ts (shared sanitizer core)',
  thresholds,
  passed,
  corpus: {
    commentCount: comments.length,
    byCategory: comments.reduce<Record<string, number>>((acc, c) => {
      acc[c.category] = (acc[c.category] ?? 0) + 1;
      return acc;
    }, {}),
    legalStructureDenominator: retention.denominator,
  },
  retention: {
    rate: Number(retention.rate.toFixed(6)),
    numerator: retention.numerator,
    denominator: retention.denominator,
    byKind: retention.byKind,
    unmatchedSample: retention.unmatched.slice(0, 20),
  },
  textFidelity: {
    charAccuracy: Number(text.charAccuracy.toFixed(6)),
    matchedChars: text.matchedChars,
    totalExpectedChars: text.totalExpectedChars,
    exactItems: text.exactItems,
    totalItems: text.totalItems,
    exactItemRate: Number(text.exactItemRate.toFixed(6)),
    mismatchSample: text.mismatches.slice(0, 20),
  },
  icons: {
    total: icons.total,
    show: icons.show,
    placeholder: icons.placeholder,
    matchRate: Number(iconMatchRate.toFixed(6)),
    mismatches: icons.mismatches.slice(0, 50),
    ledgerCountMismatches: iconLedgerIssues.slice(0, 50),
  },
};

mkdirSync(resolve(root, 'reports'), { recursive: true });
writeFileSync(resolve(root, 'reports/corpus-metrics.json'), JSON.stringify(report, null, 2) + '\n');
console.log(JSON.stringify({
  passed, comments: comments.length,
  retention: `${(retention.rate * 100).toFixed(2)}% (${retention.numerator}/${retention.denominator})`,
  charAccuracy: `${(text.charAccuracy * 100).toFixed(3)}%`,
  exactItems: `${text.exactItems}/${text.totalItems}`,
  icons: `${icons.show} show / ${icons.placeholder} placeholder, mismatches=${icons.mismatches.length}, ledgerIssues=${iconLedgerIssues.length}`,
}, null, 2));
if (!passed) {
  console.error('CORPUS AUDIT FAILED');
  process.exit(1);
}
