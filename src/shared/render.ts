import { normalizeVisibleText } from '../core/policy';
import type { RuntimeItem, SurfaceMode } from './runtime';

function textElement(tag: string, className: string, text: string): HTMLElement {
  const element = document.createElement(tag);
  element.className = className;
  element.textContent = text;
  return element;
}

export function renderItem(item: RuntimeItem, mode: SurfaceMode): HTMLElement {
  const article = document.createElement('article');
  article.className = 'score-card';
  article.dataset.fragmentId = item.source.id;
  article.dataset.fragmentNumber = String(item.source.order);
  article.dataset.order = String(item.source.order);
  article.dataset.status = item.status;
  article.dataset.branchId = item.source.branchId;
  article.dataset.branchName = item.source.branchName;
  article.dataset.voices = item.voices.join('|');
  article.dataset.caption = normalizeVisibleText(item.caption);
  article.dataset.visibleText = normalizeVisibleText(item.visibleText);
  article.dataset.sourceBytes = String(item.source.sourceBytes);
  article.id = `fragment-${item.source.id.replace(/[^A-Za-z0-9_-]/g, '_')}`;
  article.setAttribute('aria-label', `片段 ${item.source.id}`);

  const body = document.createElement('div');
  body.className = 'score-card__body';
  article.append(body);

  if (item.status === 'rejected') {
    article.classList.add('score-card--rejected');
    const content = document.createElement('div');
    content.className = 'fragment-content rejected-content';
    content.append(textElement('p', 'rejected-title', `片段 ${item.source.id}`));
    const detail =
      mode === 'preview' && item.rejection?.code
        ? `该片段未发布：${item.rejection.label}（${item.rejection.code}）。附件入口未提供。`
        : `该片段未发布：${item.rejection?.label ?? '内容未通过安全检查'}。附件入口未提供。`;
    content.append(textElement('p', 'rejected-note', detail));
    body.append(content);
    return article;
  }

  const content = document.createElement('div');
  content.className = 'fragment-content';
  const template = document.createElement('template');
  template.innerHTML = item.html;
  content.append(template.content.cloneNode(true));
  body.append(content);

  if (mode === 'preview') {
    const attachmentText = item.source.attachments.length
      ? `${item.source.attachments.length} 个附件入口逐条比对一致`
      : '无附件入口';
    const note = textElement(
      'p',
      'audit-note',
      `已通过只读复核 · 可见文字${item.visibleTextMatches ? '逐字一致' : '存在差异'} · ${attachmentText} · ` +
        `${item.voices.length} 个声部标记 · ${item.linkTexts.length} 条图注链接`,
    );
    body.append(note);
  }

  return article;
}
