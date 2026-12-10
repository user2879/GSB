import '../styles.css';
import corpusData from '../generated/corpus.json';
import { renderAnnotationCard, type RenderedAnnotation } from './render';
import type { CorpusDocument } from '../core/types';

const corpus = corpusData as unknown as CorpusDocument;
const publishedEntries = corpus.entries.filter((entry) => entry.published);
const app = document.querySelector<HTMLDivElement>('#app');
if (!app) throw new Error('缺少页面挂载点。');

app.innerHTML = `
  <div class="public-shell">
    <header class="public-hero">
      <div>
        <p class="eyebrow">石窟壁画修复组 · 公开成果</p>
        <h1>已公开病害注记</h1>
        <p class="public-intro">本页供合作院校浏览已经公开的注记。正文按原始分段与引用结构呈现，影像来源按条目顺序列出。</p>
      </div>
      <div class="public-stat">
        <strong id="published-count">${publishedEntries.length}</strong>
        <span>条公开注记</span>
      </div>
    </header>

    <section class="public-tools" aria-label="公开注记筛选">
      <label class="search-field public-search">
        <span>检索编号、洞窟或病害</span>
        <input id="public-search" type="search" placeholder="输入编号、洞窟或病害类别" autocomplete="off" />
      </label>
      <div class="filter-row" role="group" aria-label="公开注记病害筛选">
        <button type="button" class="filter-chip is-active" data-public-filter="全部">全部</button>
        <button type="button" class="filter-chip" data-public-filter="起甲">起甲</button>
        <button type="button" class="filter-chip" data-public-filter="空鼓">空鼓</button>
        <button type="button" class="filter-chip" data-public-filter="酥碱">酥碱</button>
      </div>
      <p id="public-visible-count" class="visible-count">${publishedEntries.length} 条可见</p>
    </section>

    <main id="public-grid" class="public-grid" aria-label="已公开注记"></main>
    <footer class="public-footer">石窟壁画修复组 · 只读公开成果 · 注记内容按授权范围发布</footer>
  </div>
`;

const grid = document.querySelector<HTMLElement>('#public-grid');
if (!grid) throw new Error('缺少公开注记容器。');

const rendered = new Map<string, RenderedAnnotation>();
const cards = new Map<string, HTMLElement>();
const fragment = document.createDocumentFragment();
for (const entry of publishedEntries) {
  const result = renderAnnotationCard(entry);
  result.card.dataset.search = `${entry.annotationId} ${entry.sourceId} ${entry.location} ${entry.lesionType} ${entry.description}`.toLowerCase();
  rendered.set(entry.annotationId, result);
  cards.set(entry.annotationId, result.card);
  fragment.append(result.card);
}
grid.replaceChildren(fragment);

let activeFilter = '全部';
const searchInput = document.querySelector<HTMLInputElement>('#public-search');
const visibleCount = document.querySelector<HTMLElement>('#public-visible-count');

function updateVisibility(): void {
  const query = (searchInput?.value ?? '').trim().toLowerCase();
  let count = 0;
  for (const entry of publishedEntries) {
    const card = cards.get(entry.annotationId);
    if (!card) continue;
    const typeMatches = activeFilter === '全部' || entry.lesionType === activeFilter;
    const queryMatches = !query || (card.dataset.search ?? '').includes(query);
    const visible = typeMatches && queryMatches;
    card.hidden = !visible;
    if (visible) count += 1;
  }
  if (visibleCount) visibleCount.textContent = `${count} 条可见`;
  document.body.dataset.visibleNotes = String(count);
}

searchInput?.addEventListener('input', updateVisibility);
document.querySelectorAll<HTMLButtonElement>('[data-public-filter]').forEach((button) => {
  button.addEventListener('click', () => {
    activeFilter = button.dataset.publicFilter ?? '全部';
    document.querySelectorAll<HTMLButtonElement>('[data-public-filter]').forEach((candidate) => {
      candidate.classList.toggle('is-active', candidate === button);
    });
    updateVisibility();
  });
});

updateVisibility();
document.body.dataset.publicReady = 'true';
document.body.dataset.publishedCount = String(publishedEntries.length);

window.__publicAnnotations = {
  count: publishedEntries.length,
  ids: publishedEntries.map((entry) => entry.annotationId),
  rendered: () => rendered.size,
};

declare global {
  interface Window {
    __publicAnnotations: {
      count: number;
      ids: string[];
      rendered: () => number;
    };
  }
}
