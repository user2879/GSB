import './editor.css';
import type { Dataset, PipelineResult, Verdict, VerdictCategory } from '../shared/types';
import { runPipeline, CATEGORY_LABEL } from '../shared/pipeline';

const DATASET_URL = '/datasets/dataset-260.json';

interface State {
  dataset: Dataset | null;
  results: PipelineResult[];
  tab: 'editor' | 'conclusions' | 'prep';
  activityFilter: string;
  verdictFilter: Verdict | 'all';
  selectedId: string | null;
}

const state: State = {
  dataset: null,
  results: [],
  tab: 'editor',
  activityFilter: 'all',
  verdictFilter: 'all',
  selectedId: null,
};

const VERDICT_LABEL: Record<Verdict, string> = {
  retain: '保留',
  reject: '拒绝',
  review: '人工复核',
  internal: '内部不可公开',
};

function el<K extends keyof HTMLElementTagNameMap>(tag: K, className = '', text = ''): HTMLElementTagNameMap[K] {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text) node.textContent = text;
  return node;
}

function renderTabs(): string {
  const tabs: [State['tab'], string][] = [
    ['editor', '活动编辑视图'],
    ['conclusions', '内容结论视图'],
    ['prep', '筹备区段（内部）'],
  ];
  return tabs.map(([key, label]) =>
    `<button class="tab ${state.tab === key ? 'active' : ''}" data-tab="${key}">${label}</button>`).join('');
}

function renderEditor(results: PipelineResult[]): string {
  const visible = results.filter((r) => r.publicVisible);
  const cards = visible.map((r) => {
    const activity = state.dataset!.activities.find((a) => a.id === r.fragment.activityId);
    return `<article class="work-card" data-id="${r.fragment.id}">
      <div class="card-head">
        <span class="frag-id">${r.fragment.id}</span>
        <span class="activity-tag">${activity?.name ?? r.fragment.activityId}</span>
        <span class="verdict verdict-${r.verdict.verdict}">${VERDICT_LABEL[r.verdict.verdict]}</span>
      </div>
      <div class="card-body rendered">${r.safeHtml}</div>
      <details class="raw-box"><summary>查看原始片段</summary><pre></pre></details>
    </article>`;
  }).join('');
  return `<div class="toolbar">
      <label>活动筛选 <select id="activity-filter">
        <option value="all">全部活动</option>
        ${state.dataset!.activities.map((a) => `<option value="${a.id}">${a.name}</option>`).join('')}
      </select></label>
      <span class="count-note">公开可见片段 ${visible.length} 段（筹备区段已排除）</span>
    </div>
    <div class="card-grid">${cards}</div>`;
}

function renderConclusions(results: PipelineResult[]): string {
  const filtered = results.filter((r) =>
    (state.activityFilter === 'all' || r.fragment.activityId === state.activityFilter) &&
    (state.verdictFilter === 'all' || r.verdict.verdict === state.verdictFilter));
  const rows = filtered.map((r) => {
    const activity = state.dataset!.activities.find((a) => a.id === r.fragment.activityId);
    return `<tr data-id="${r.fragment.id}">
      <td>${r.verdict.fragmentId}</td>
      <td>${r.verdict.activityId} · ${activity?.name ?? ''}</td>
      <td><span class="verdict verdict-${r.verdict.verdict}">${VERDICT_LABEL[r.verdict.verdict]}</span></td>
      <td>${CATEGORY_LABEL[r.verdict.category as VerdictCategory]}</td>
      <td class="reason-cell">${r.verdict.reason}</td>
      <td>${r.publicVisible ? '公开页可见' : '不进入公开页'}</td>
    </tr>`;
  }).join('');
  return `<div class="toolbar">
      <label>活动 <select id="activity-filter">
        <option value="all">全部活动</option>
        ${state.dataset!.activities.map((a) => `<option value="${a.id}">${a.name}</option>`).join('')}
      </select></label>
      <label>结论 <select id="verdict-filter">
        <option value="all">全部</option>
        <option value="retain">保留</option>
        <option value="reject">拒绝</option>
        <option value="review">人工复核</option>
        <option value="internal">内部不可公开</option>
      </select></label>
      <span class="count-note">结论 ${filtered.length} 条，均可按片段编号与活动查回</span>
    </div>
    <table class="conclusion-table"><thead><tr>
      <th>片段编号</th><th>所属活动</th><th>结论</th><th>类别</th><th>说明</th><th>公开呈现</th>
    </tr></thead><tbody>${rows}</tbody></table>`;
}

function renderPrep(results: PipelineResult[]): string {
  const prep = results.filter((r) => r.verdict.prep);
  const groups = new Map<string, PipelineResult[]>();
  for (const r of prep) {
    const list = groups.get(r.fragment.activityId) ?? [];
    list.push(r);
    groups.set(r.fragment.activityId, list);
  }
  const sections = [...groups.entries()].map(([activityId, list]) => {
    const activity = state.dataset!.activities.find((a) => a.id === activityId);
    return `<section class="prep-group">
      <h3>${activity?.name ?? activityId}（${activityId}）· ${list.length} 段</h3>
      ${list.map((r) => `<div class="prep-item">
        <span class="frag-id">${r.fragment.id}</span>
        <span class="verdict verdict-internal">内部不可公开</span>
        <p>${r.verdict.reason}</p>
      </div>`).join('')}
    </section>`;
  }).join('');
  return `<div class="toolbar"><span class="count-note">筹备区段共 ${prep.length} 段，仅在此内部视图留痕，公开页片段数为 0</span></div>${sections}`;
}

function render(): void {
  const app = document.querySelector<HTMLDivElement>('#app')!;
  if (!state.dataset) {
    app.innerHTML = '<p class="loading">正在加载数据集…</p>';
    return;
  }
  app.innerHTML = `<header class="work-header">
      <h1>志愿活动内容工作台</h1>
      <p class="internal-note">内部工具 · 含筹备区段，禁止随公开站点发布</p>
      <nav class="tabs">${renderTabs()}</nav>
    </header>
    <main class="work-main">${
      state.tab === 'editor' ? renderEditor(state.results) :
      state.tab === 'conclusions' ? renderConclusions(state.results) :
      renderPrep(state.results)
    }</main>`;

  app.querySelectorAll<HTMLButtonElement>('.tab').forEach((btn) => {
    btn.addEventListener('click', () => {
      state.tab = btn.dataset.tab as State['tab'];
      state.activityFilter = 'all';
      state.verdictFilter = 'all';
      render();
    });
  });
  const activitySelect = app.querySelector<HTMLSelectElement>('#activity-filter');
  if (activitySelect) {
    activitySelect.value = state.activityFilter;
    activitySelect.addEventListener('change', () => {
      state.activityFilter = activitySelect.value;
      render();
    });
  }
  const verdictSelect = app.querySelector<HTMLSelectElement>('#verdict-filter');
  if (verdictSelect) {
    verdictSelect.value = state.verdictFilter;
    verdictSelect.addEventListener('change', () => {
      state.verdictFilter = verdictSelect.value as State['verdictFilter'];
      render();
    });
  }
  app.querySelectorAll<HTMLElement>('.work-card').forEach((card) => {
    const pre = card.querySelector('pre');
    const id = card.dataset.id!;
    const raw = state.results.find((r) => r.fragment.id === id)?.fragment.html ?? '';
    if (pre) pre.textContent = raw;
  });
}

async function bootstrap(): Promise<void> {
  const response = await fetch(DATASET_URL);
  state.dataset = await response.json() as Dataset;
  state.results = runPipeline(state.dataset);
  render();
}

void el;
void bootstrap();
