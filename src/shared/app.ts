import type { FilterState, RenderMetrics } from '../core/types';
import { normalizeVisibleText } from '../core/policy';
import { renderItem } from './render';
import {
  auditRenderedBook,
  collectTargetReport,
  loadScorebook,
  type AuditReport,
  type LoadedBook,
  type RuntimeItem,
  type SurfaceMode,
  type TargetReport,
} from './runtime';

interface SummaryView {
  total: number;
  published: number;
  rejected: number;
  buildVisibleAgreement: number;
  buildAttachmentMismatches: number;
  buildRetention: number;
}

export interface ScorebookApi {
  ready: Promise<void>;
  getSummary(): SummaryView;
  getItems(): Array<{
    id: string;
    order: number;
    status: string;
    branchId: string;
    voices: string[];
    caption: string;
    attachmentCount: number;
  }>;
  getMetrics(): RenderMetrics;
  audit(): AuditReport;
  getTargets(fragmentId: string): TargetReport[];
  getFilterCandidates(): { branches: Array<{ id: string; name: string }>; voices: string[] };
  getFilteredIds(): string[];
  filter(state: Partial<FilterState>): number;
  clearFilters(): void;
  getVisibleText(fragmentId: string): string | null;
}

declare global {
  interface Window {
    __scorebook?: ScorebookApi;
  }
}

function p95(values: number[]): number {
  if (!values.length) return 0;
  const sorted = [...values].sort((left, right) => left - right);
  return sorted[Math.max(0, Math.ceil(sorted.length * 0.95) - 1)] ?? 0;
}

class MetricsCollector {
  readonly renderStartedAt = performance.now();
  renderFinishedAt = 0;
  readonly itemSamples: number[] = [];
  cls = 0;
  cspViolations = 0;
  scriptExecutionSignals = 0;

  constructor() {
    if ('PerformanceObserver' in window) {
      try {
        const observer = new PerformanceObserver((list) => {
          for (const entry of list.getEntries() as Array<PerformanceEntry & { value?: number; hadRecentInput?: boolean }>) {
            if (entry.entryType === 'layout-shift' && !entry.hadRecentInput) this.cls += entry.value ?? 0;
          }
        });
        observer.observe({ type: 'layout-shift', buffered: true });
      } catch {
        // Layout shift observation is best-effort in older Chromium builds.
      }
    }

    document.addEventListener('securitypolicyviolation', (event) => {
      this.cspViolations += 1;
      if (event.violatedDirective.startsWith('script-src')) this.scriptExecutionSignals += 1;
    });
  }

  markItem(duration: number): void {
    this.itemSamples.push(duration);
  }

  finish(): void {
    this.renderFinishedAt = performance.now();
    const globalWindow = window as unknown as Record<string, unknown>;
    if (globalWindow.__fragmentExecuted || globalWindow.__injected) this.scriptExecutionSignals += 1;
  }

  resourceStats(allowlist: readonly string[]): { requests: number; offAllowlist: number; jsCssBytes: number } {
    const resources = performance.getEntriesByType('resource') as PerformanceResourceTiming[];
    let requests = 0;
    let offAllowlist = 0;
    let jsCssBytes = 0;
    for (const resource of resources) {
      if (/^(?:data|blob):/i.test(resource.name)) continue;
      let url: URL;
      try {
        url = new URL(resource.name);
      } catch {
        continue;
      }
      requests += 1;
      const sameOrigin = url.origin === location.origin;
      const allowed = sameOrigin || allowlist.some((host) => host.toLowerCase() === url.hostname.toLowerCase());
      if (!allowed) offAllowlist += 1;
      const isScriptOrStyle =
        resource.initiatorType === 'script' ||
        resource.initiatorType === 'link' ||
        /\.(?:js|css)(?:$|\?)/i.test(url.pathname);
      if (isScriptOrStyle) {
        jsCssBytes += resource.encodedBodySize || resource.transferSize || resource.decodedBodySize || 0;
      }
    }
    return { requests, offAllowlist, jsCssBytes };
  }
}

function makeItemView(item: RuntimeItem) {
  return {
    id: item.source.id,
    order: item.source.order,
    status: item.status,
    branchId: item.source.branchId,
    voices: [...item.voices],
    caption: item.caption,
    attachmentCount: item.attachments.length,
  };
}

function addOption(select: HTMLSelectElement, value: string, label: string): void {
  const option = document.createElement('option');
  option.value = value;
  option.textContent = label;
  select.append(option);
}

export function bootstrap(mode: SurfaceMode): void {
  document.documentElement.dataset.surface = mode;
  const metrics = new MetricsCollector();
  const list = document.getElementById('score-list') as HTMLElement;
  const resultSummary = document.getElementById('result-summary') as HTMLElement;
  const loadingDetail = document.getElementById('loading-detail') as HTMLElement;
  const emptyState = document.getElementById('empty-state') as HTMLElement;
  const branchFilter = document.getElementById('branch-filter') as HTMLSelectElement | null;
  const voiceFilter = document.getElementById('voice-filter') as HTMLSelectElement | null;
  const keywordFilter = document.getElementById('keyword-filter') as HTMLInputElement | null;
  const clearFilters = document.getElementById('clear-filters') as HTMLButtonElement | null;

  let loaded: LoadedBook | null = null;
  let filters: FilterState = { branchId: '', voice: '', keyword: '', fragmentId: '' };
  let branches: Array<{ id: string; name: string }> = [];
  let voices: string[] = [];

  const getSummary = (): SummaryView => ({
    total: loaded?.book.summary.total ?? 0,
    published: loaded?.book.summary.published ?? 0,
    rejected: loaded?.book.summary.rejected ?? 0,
    buildVisibleAgreement: loaded?.book.summary.visibleTextAgreement ?? 0,
    buildAttachmentMismatches: loaded?.book.summary.attachmentMismatches ?? 0,
    buildRetention: loaded?.book.summary.captionVoiceAttachmentRetention ?? 0,
  });

  const getMetrics = (): RenderMetrics => {
    const resource = metrics.resourceStats(loaded?.book.allowlist ?? []);
    return {
      totalItems: loaded?.items.length ?? 0,
      publishedItems: loaded?.items.filter((item) => item.status === 'published').length ?? 0,
      rejectedItems: loaded?.items.filter((item) => item.status === 'rejected').length ?? 0,
      renderStartedAt: metrics.renderStartedAt,
      renderFinishedAt: metrics.renderFinishedAt,
      renderTotalMs: metrics.renderFinishedAt ? metrics.renderFinishedAt - metrics.renderStartedAt : 0,
      p95ItemMs: p95(metrics.itemSamples),
      maxItemMs: Math.max(0, ...metrics.itemSamples),
      cls: metrics.cls,
      jsCssBytes: resource.jsCssBytes,
      scriptExecutionSignals: metrics.scriptExecutionSignals,
      cspViolations: metrics.cspViolations,
      blockedUrlAttempts: loaded?.blockedUrlAttempts ?? 0,
      resourceRequests: resource.requests,
      offAllowlistRequests: resource.offAllowlist,
    };
  };

  const getCards = (): HTMLElement[] => [...list.querySelectorAll<HTMLElement>('.score-card')];

  const filterPublished = (keyword: string): number => {
    if (!loaded) return 0;
    const active = Boolean(filters.branchId || filters.voice || filters.keyword);
    const normalizedKeyword = normalizeVisibleText(filters.keyword).toLocaleLowerCase('zh-CN');
    const cards = getCards();
    let publishedVisible = 0;
    for (const card of cards) {
      const status = card.dataset.status;
      if (status === 'rejected') {
        card.hidden = active;
        continue;
      }
      const branchMatches = !filters.branchId || card.dataset.branchId === filters.branchId;
      const voiceMatches = !filters.voice || (card.dataset.voices ?? '').split('|').includes(filters.voice);
      const haystack = `${card.dataset.caption ?? ''} ${card.dataset.visibleText ?? ''}`.toLocaleLowerCase('zh-CN');
      const keywordMatches = !normalizedKeyword || haystack.includes(normalizedKeyword);
      const visible = branchMatches && voiceMatches && keywordMatches;
      card.hidden = !visible;
      if (visible) publishedVisible += 1;
    }

    if (active) {
      resultSummary.textContent = `筛选到 ${publishedVisible} 条已发布谱页`;
      loadingDetail.textContent = keyword
        ? `关键词“${keyword.slice(0, 48)}”只匹配已发布内容；未发布位置不参与筛选。`
        : '未发布位置不参与筛选，也不会成为筛选候选。';
    } else {
      const rejected = loaded.items.length - loaded.items.filter((item) => item.status === 'published').length;
      resultSummary.textContent = `已发布 ${loaded.items.filter((item) => item.status === 'published').length} 条谱页 · 未发布位置 ${rejected} 个`;
      loadingDetail.textContent = '附件入口仅出现在已发布片段中；未发布片段只保留编号与说明。';
    }
    emptyState.hidden = !active || publishedVisible > 0;
    return publishedVisible;
  };

  const updateUrl = (): void => {
    const params = new URLSearchParams(location.search);
    for (const [key, value] of [
      ['branch', filters.branchId],
      ['voice', filters.voice],
      ['q', filters.keyword],
    ] as const) {
      if (value) params.set(key, value);
      else params.delete(key);
    }
    const query = params.toString();
    history.replaceState(null, '', `${location.pathname}${query ? `?${query}` : ''}${location.hash}`);
  };

  const applyFilters = (updateHistory: boolean): number => {
    if (!loaded) return 0;
    for (const card of getCards()) card.classList.remove('is-targeted');
    if (filters.fragmentId) {
      const target = getCards().find((card) => card.dataset.fragmentId === filters.fragmentId);
      if (target && target.dataset.status === 'published') target.classList.add('is-targeted');
    }
    const count = filterPublished(filters.keyword);
    if (updateHistory) updateUrl();
    return count;
  };

  const api: ScorebookApi = {
    ready: Promise.resolve(),
    getSummary,
    getItems: () => (loaded?.items ?? []).map(makeItemView),
    getMetrics,
    audit: () => (loaded ? auditRenderedBook(loaded, list) : {
      totalOrderMatches: false,
      published: 0,
      rejected: 0,
      visibleTextAgreement: 0,
      attachmentMismatches: 0,
      inlineOwnershipMismatches: 0,
      inlineStructureMismatches: 0,
      voiceMarkerMismatches: 0,
      linkTextMismatches: 0,
      attachmentNameMismatches: 0,
      rejectedWithInteractiveTargets: 0,
      rejectedAttachmentIds: 0,
      filterCandidatesFromRejected: 0,
    }),
    getTargets: (fragmentId: string) => {
      if (!loaded) return [];
      const item = loaded.items.find((candidate) => candidate.source.id === fragmentId);
      const card = getCards().find((candidate) => candidate.dataset.fragmentId === fragmentId);
      return item && card ? collectTargetReport(item, card, loaded.book.allowlist) : [];
    },
    getFilterCandidates: () => ({ branches: branches.map((branch) => ({ ...branch })), voices: [...voices] }),
    getFilteredIds: () =>
      getCards().filter((card) => !card.hidden).map((card) => card.dataset.fragmentId ?? '').filter(Boolean),
    filter: (state: Partial<FilterState>) => {
      filters = { ...filters, ...state };
      if (branchFilter) branchFilter.value = filters.branchId;
      if (voiceFilter) voiceFilter.value = filters.voice;
      if (keywordFilter) keywordFilter.value = filters.keyword;
      return applyFilters(false);
    },
    clearFilters: () => {
      filters = { branchId: '', voice: '', keyword: '', fragmentId: filters.fragmentId };
      if (branchFilter) branchFilter.value = '';
      if (voiceFilter) voiceFilter.value = '';
      if (keywordFilter) keywordFilter.value = '';
      applyFilters(true);
    },
    getVisibleText: (fragmentId: string) => {
      const card = getCards().find((candidate) => candidate.dataset.fragmentId === fragmentId);
      return card ? normalizeVisibleText(card.querySelector('.fragment-content')?.textContent ?? '') : null;
    },
  };
  window.__scorebook = api;

  api.ready = (async () => {
    try {
      loaded = await loadScorebook();
      const publishedItems = loaded.items.filter((item) => item.status === 'published');
      branches = [...new Map(publishedItems.map((item) => [item.source.branchId, item.source.branchName])).entries()]
        .map(([id, name]) => ({ id, name }))
        .sort((left, right) => left.id.localeCompare(right.id));
      voices = [...new Set(publishedItems.flatMap((item) => item.voices))].sort((left, right) => left.localeCompare(right, 'zh-CN'));

      const params = new URLSearchParams(location.search);
      const requestedBranch = params.get('branch') ?? '';
      const requestedVoice = params.get('voice') ?? '';
      const requestedKeyword = (params.get('q') ?? '').slice(0, 200);
      const requestedFragment = (params.get('fragment') ?? '').slice(0, 64);
      filters = {
        branchId: branches.some((branch) => branch.id === requestedBranch) ? requestedBranch : '',
        voice: voices.includes(requestedVoice) ? requestedVoice : '',
        keyword: requestedKeyword,
        fragmentId: loaded.items.some((item) => item.source.id === requestedFragment) ? requestedFragment : '',
      };

      if (mode === 'public' && branchFilter && voiceFilter && keywordFilter && clearFilters) {
        branchFilter.replaceChildren();
        addOption(branchFilter, '', '全部已发布分团');
        for (const branch of branches) addOption(branchFilter, branch.id, branch.name);
        voiceFilter.replaceChildren();
        addOption(voiceFilter, '', '全部声部');
        for (const voice of voices) addOption(voiceFilter, voice, voice);
        branchFilter.value = filters.branchId;
        voiceFilter.value = filters.voice;
        keywordFilter.value = filters.keyword;
        branchFilter.disabled = false;
        voiceFilter.disabled = false;
        keywordFilter.disabled = false;
        clearFilters.disabled = false;

        branchFilter.addEventListener('change', () => {
          filters.branchId = branchFilter.value;
          applyFilters(true);
        });
        voiceFilter.addEventListener('change', () => {
          filters.voice = voiceFilter.value;
          applyFilters(true);
        });
        keywordFilter.addEventListener('input', () => {
          filters.keyword = keywordFilter.value.slice(0, 200);
          applyFilters(true);
        });
        clearFilters.addEventListener('click', () => api.clearFilters());
      }

      const fragment = document.createDocumentFragment();
      for (const item of loaded.items) {
        const start = performance.now();
        const card = renderItem(item, mode);
        metrics.markItem(performance.now() - start);
        fragment.append(card);
      }
      list.replaceChildren(fragment);
      list.setAttribute('aria-busy', 'false');
      metrics.finish();

      applyFilters(false);
      if (mode === 'preview') {
        const published = loaded.items.filter((item) => item.status === 'published').length;
        resultSummary.textContent = `共 ${loaded.items.length} 条片段 · 通过 ${published} · 拒绝 ${loaded.items.length - published}`;
        loadingDetail.textContent =
          `构建期可见文字一致率 ${loaded.book.summary.visibleTextAgreement.toFixed(2)}% · ` +
          `附件错配 ${loaded.book.summary.attachmentMismatches} 条 · ` +
          `图注/声部/附件保留率 ${loaded.book.summary.captionVoiceAttachmentRetention.toFixed(2)}%`;
      }
    } catch (error) {
      list.setAttribute('aria-busy', 'false');
      resultSummary.textContent = '共享清单载入失败';
      loadingDetail.textContent = error instanceof Error ? error.message : '未知错误';
      emptyState.hidden = false;
      emptyState.textContent = '当前无法取得共享谱页，请稍后重试。';
    }
  })();
}
