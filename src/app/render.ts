import { renderIR } from '../core/dom.js';
import { sanitizeConditionTemplate } from '../core/sanitize.js';
import type { HostAllowlist } from '../core/types.js';
import type { DashboardCondition } from './data.js';

export interface RenderSummary {
  count: number;
  emptyCount: number;
  singleTextCount: number;
  duplicateContentCount: number;
  uniqueSourceCount: number;
  renderedElements: number;
  renderedTextNodes: number;
  lists: number;
  listItems: number;
  tables: number;
  tableCells: number;
  emphasis: number;
  elapsedMs: number;
}

function element(tag: string, className?: string, text?: string): HTMLElement {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
}

function contentHash(condition: DashboardCondition): string {
  let hash = 0x811c9dc5;
  const feed = (value: string): void => {
    for (let index = 0; index < value.length; index += 1) {
      hash ^= value.charCodeAt(index);
      hash = Math.imul(hash, 0x01000193) >>> 0;
    }
    hash ^= 0x1f;
    hash = Math.imul(hash, 0x01000193) >>> 0;
  };
  feed(condition.template);
  const token = /\{\{\s*([A-Za-z0-9_.:-]{1,96})\s*\}\}/g;
  const used = new Set<string>();
  for (const match of condition.template.matchAll(token)) {
    if (match[1]) used.add(match[1].toLowerCase());
  }
  for (const key of [...used].sort()) {
    feed(key);
    const value = condition.values[key] ?? condition.values[Object.keys(condition.values).find((candidate) => candidate.toLowerCase() === key) ?? ''];
    feed(typeof value === 'string' ? value : String(value ?? ''));
  }
  return hash.toString(16).padStart(8, '0');
}

function sourceReference(condition: DashboardCondition, className: string): HTMLElement {
  const reference = element('span', className);
  reference.dataset.sourceId = condition.sourceId;
  reference.dataset.sourceLocation = condition.location;
  reference.title = `资料来源编号 ${condition.sourceId} · 位置 ${condition.location}`;

  const source = element('bdi', 'source-id', condition.sourceId);
  const separator = element('span', 'source-separator', ' · ');
  const location = element('bdi', 'source-location', condition.location);
  reference.append(source, separator, location);
  return reference;
}

function metric(
  label: string,
  value: string,
  unit: string,
  condition: DashboardCondition,
  field: 'opening' | 'waterLevel',
): HTMLElement {
  const wrapper = element('div', 'metric');
  wrapper.dataset.metric = field;

  const heading = element('span', 'metric-label', label);
  const reading = element('span', 'metric-reading');
  const number = element('strong', 'metric-value', value);
  number.dataset.field = field;
  const suffix = element('span', 'metric-unit', unit);
  reading.append(number, suffix);
  const reference = sourceReference(condition, 'metric-source');
  reference.setAttribute('aria-label', `${label}资料来源：${condition.sourceId}，${condition.location}`);
  wrapper.append(heading, reading, reference);
  return wrapper;
}

function makeCard(
  condition: DashboardCondition,
  allowlist: HostAllowlist,
  baseUrl: string,
  duplicateOf: number | null,
): { card: HTMLElement; stats: ReturnType<typeof sanitizeConditionTemplate>['stats'] } {
  const card = element('article', 'condition-card');
  card.dataset.conditionKey = condition.key;
  card.dataset.sourceId = condition.sourceId;
  card.dataset.sourceLocation = condition.location;
  card.dataset.sourceOrder = String(condition.sourceOrder);

  const header = element('header', 'condition-header');
  const headingBlock = element('div', 'condition-heading');
  const order = element('span', 'condition-order', `#${String(condition.sourceOrder).padStart(3, '0')}`);
  const title = element('h2', 'condition-title', condition.gateName);
  const gateId = element('span', 'gate-id', condition.gateId);
  headingBlock.append(order, title, gateId);
  const sourceBadge = sourceReference(condition, 'source-badge');
  header.append(headingBlock, sourceBadge);

  const metrics = element('div', 'metrics');
  metrics.append(
    metric('开度', condition.opening, 'm', condition, 'opening'),
    metric('水位', condition.waterLevel, 'm', condition, 'waterLevel'),
  );

  const instruction = element('section', 'instruction');
  const instructionHeader = element('div', 'instruction-header');
  const instructionTitle = element('h3', 'instruction-title', '操作提示与工况记录');
  const flags = element('span', 'content-flags');
  if (condition.declaredEmpty) flags.append(element('span', 'flag flag-empty', '空白条目'));
  if (condition.declaredSingleText) flags.append(element('span', 'flag flag-single', '单文本节点'));
  if (duplicateOf !== null) flags.append(element('span', 'flag flag-duplicate', `内容同第 ${duplicateOf} 条`));
  instructionHeader.append(instructionTitle, flags);

  const content = element('div', 'condition-content');
  content.dataset.contentRole = 'condition';
  const length = condition.template.length;
  content.classList.add(
    condition.declaredEmpty || length <= 2200
      ? 'content-size-1'
      : length <= 4500
        ? 'content-size-2'
        : length <= 9000
          ? 'content-size-3'
          : length <= 18000
            ? 'content-size-4'
            : 'content-size-5',
  );
  const sanitized = sanitizeConditionTemplate(condition.template, condition.values, {
    allowlist,
    baseUrl,
  });
  content.appendChild(renderIR(sanitized.nodes, document));
  if (sanitized.nodes.length === 0) content.classList.add('is-empty');
  instruction.append(instructionHeader, content);
  card.append(header, metrics, instruction);

  return { card, stats: sanitized.stats };
}

export interface RenderOutput {
  summary: RenderSummary;
}

export function renderDashboard(
  conditions: DashboardCondition[],
  allowlist: HostAllowlist,
  cardsHost: HTMLElement,
  summaryHost: HTMLElement,
): RenderOutput {
  const started = performance.now();
  const fragment = document.createDocumentFragment();
  const firstIndexBySignature = new Map<string, number>();
  const totals = {
    emptyCount: 0,
    singleTextCount: 0,
    duplicateContentCount: 0,
    renderedElements: 0,
    renderedTextNodes: 0,
    lists: 0,
    listItems: 0,
    tables: 0,
    tableCells: 0,
    emphasis: 0,
  };
  const uniqueSources = new Set<string>();

  for (const condition of conditions) {
    const provisionalSignature = contentHash(condition);
    const seen = firstIndexBySignature.get(provisionalSignature);
    let duplicateOf: number | null = null;
    if (seen !== undefined) {
      duplicateOf = seen;
      totals.duplicateContentCount += 1;
    } else {
      firstIndexBySignature.set(provisionalSignature, condition.sourceOrder);
    }

    const built = makeCard(condition, allowlist, document.baseURI, duplicateOf);
    fragment.appendChild(built.card);
    if (condition.declaredEmpty) totals.emptyCount += 1;
    if (condition.declaredSingleText) totals.singleTextCount += 1;
    totals.renderedElements += built.stats.elements;
    totals.renderedTextNodes += built.stats.textNodes;
    totals.lists += built.stats.lists;
    totals.listItems += built.stats.listItems;
    totals.tables += built.stats.tables;
    totals.tableCells += built.stats.tableCells;
    totals.emphasis += built.stats.emphasis;
    uniqueSources.add(condition.sourceId);
  }

  cardsHost.replaceChildren(fragment);
  const summary: RenderSummary = {
    count: conditions.length,
    uniqueSourceCount: uniqueSources.size,
    ...totals,
    elapsedMs: performance.now() - started,
  };
  summaryHost.textContent = `共 ${summary.count} 条工况 · 来源编号 ${summary.uniqueSourceCount} 个 · 空白条目 ${summary.emptyCount} 条 · 单文本节点 ${summary.singleTextCount} 条 · 重复内容 ${summary.duplicateContentCount} 条`;
  return { summary };
}
