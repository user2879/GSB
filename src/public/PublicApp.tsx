import { useEffect, useMemo, useState } from 'react';
import type { CorpusDataset, InscriptionRecord } from '../domain/inscription';
import { InscriptionCard } from './InscriptionCard';

const PAGE_SIZE = 20;

type FilterKey =
  | 'all'
  | 'source-valid'
  | 'source-invalid'
  | 'source-missing'
  | 'preview-allowed'
  | 'preview-restricted'
  | 'preview-absent'
  | 'empty-body';

const FILTER_OPTIONS: Array<{ value: FilterKey; label: string }> = [
  { value: 'all', label: '全部题记' },
  { value: 'source-valid', label: '来源为登记合法链接' },
  { value: 'source-invalid', label: '来源被拦截' },
  { value: 'source-missing', label: '无来源链接' },
  { value: 'preview-allowed', label: '预览可呈现' },
  { value: 'preview-restricted', label: '预览受限' },
  { value: 'preview-absent', label: '无预览区' },
  { value: 'empty-body', label: '空正文' }
];

function readInitialQuery(): string {
  if (typeof window === 'undefined') return '';
  return new URLSearchParams(window.location.search).get('id')?.trim().toUpperCase() ?? '';
}

function readInitialExpandedId(records: InscriptionRecord[]): string | null {
  if (typeof window === 'undefined') return null;
  const params = new URLSearchParams(window.location.search);
  const id = params.get('id')?.trim().toUpperCase();
  const shouldOpen = params.get('open') === '1';
  return shouldOpen && id && records.some((record) => record.id === id) ? id : null;
}

function matchesFilter(record: InscriptionRecord, filter: FilterKey): boolean {
  switch (filter) {
    case 'source-valid':
      return record.source.status === 'valid';
    case 'source-invalid':
      return record.source.status === 'invalid';
    case 'source-missing':
      return record.source.status === 'missing';
    case 'preview-allowed':
      return record.preview.decision === 'allowed';
    case 'preview-restricted':
      return record.preview.decision === 'restricted';
    case 'preview-absent':
      return record.preview.decision === 'absent';
    case 'empty-body':
      return record.body.length === 0;
    case 'all':
    default:
      return true;
  }
}

export function PublicApp() {
  const [records, setRecords] = useState<InscriptionRecord[] | null>(null);
  const [loadError, setLoadError] = useState<string | null>(null);
  const [reloadToken, setReloadToken] = useState(0);
  const [query, setQuery] = useState<string>(readInitialQuery);
  const [filter, setFilter] = useState<FilterKey>('all');
  const [page, setPage] = useState(1);
  const [expandedId, setExpandedId] = useState<string | null>(null);

  useEffect(() => {
    let active = true;
    setLoadError(null);
    fetch(new URL('data/inscriptions.json', document.baseURI), { headers: { Accept: 'application/json' } })
      .then((response) => {
        if (!response.ok) throw new Error(`HTTP ${response.status}`);
        return response.json() as Promise<CorpusDataset>;
      })
      .then((dataset) => {
        if (!active) return;
        setRecords(dataset.records);
        setExpandedId(readInitialExpandedId(dataset.records));
        window.dispatchEvent(new CustomEvent('grotto:public-ready', { detail: { count: dataset.count } }));
      })
      .catch((error: unknown) => {
        if (!active) return;
        setLoadError(error instanceof Error ? error.message : '语料加载失败');
      });
    return () => {
      active = false;
    };
  }, [reloadToken]);

  useEffect(() => {
    setPage(1);
  }, [query, filter]);

  const counts = useMemo(() => {
    const result = {
      total: records?.length ?? 0,
      validSource: 0,
      invalidSource: 0,
      missingSource: 0,
      allowedPreview: 0,
      restrictedPreview: 0,
      absentPreview: 0,
      emptyBody: 0
    };
    for (const record of records ?? []) {
      if (record.source.status === 'valid') result.validSource += 1;
      if (record.source.status === 'invalid') result.invalidSource += 1;
      if (record.source.status === 'missing') result.missingSource += 1;
      if (record.preview.decision === 'allowed') result.allowedPreview += 1;
      if (record.preview.decision === 'restricted') result.restrictedPreview += 1;
      if (record.preview.decision === 'absent') result.absentPreview += 1;
      if (record.body.length === 0) result.emptyBody += 1;
    }
    return result;
  }, [records]);

  const filteredRecords = useMemo(() => {
    const keyword = query.trim().toLowerCase();
    return (records ?? []).filter((record) => {
      if (!matchesFilter(record, filter)) return false;
      if (!keyword) return true;
      const haystack = [
        record.id,
        record.batchId,
        record.cave.code,
        record.cave.name,
        record.cave.region,
        record.niche.code,
        record.niche.label,
        record.niche.wall,
        record.body,
        record.source.raw ?? '',
        record.source.host ?? '',
        record.source.registryEntry?.institutionName ?? '',
        record.bodyOwnership.ownerName,
        record.submissionInstitution.institutionName,
        record.preview.title ?? ''
      ].join('\n').toLowerCase();
      return haystack.includes(keyword);
    });
  }, [records, query, filter]);

  const pageCount = Math.max(1, Math.ceil(filteredRecords.length / PAGE_SIZE));
  const safePage = Math.min(page, pageCount);
  const pageRecords = filteredRecords.slice((safePage - 1) * PAGE_SIZE, safePage * PAGE_SIZE);
  const pageNumbers = Array.from({ length: pageCount }, (_, index) => index + 1).filter((number) => {
    if (pageCount <= 9) return true;
    return number === 1 || number === pageCount || Math.abs(number - safePage) <= 1;
  });

  const toggleRecord = (id: string) => {
    setExpandedId((current) => (current === id ? null : id));
  };

  const goToPage = (nextPage: number) => {
    setPage(Math.min(Math.max(1, nextPage), pageCount));
    setExpandedId(null);
  };

  return (
    <>
      <header className="site-header">
        <div className="header-inner">
          <div className="brand">
            <span className="brand-seal" aria-hidden="true">窟</span>
            <div className="brand-text">
              <h1 className="brand-title">石窟寺题记公开注释页</h1>
              <p className="brand-subtitle">本地 560 条题记 · 释文 / 窟龛 / 登记拓片来源 / 安全预览</p>
            </div>
          </div>
          <nav className="header-nav" aria-label="站点入口">
            <a className="nav-link" href="./admin.html" data-testid="admin-entry">管理员核对台</a>
          </nav>
        </div>
      </header>

      <main className="page">
        <p className="intro">
          本页为对外只读版本。每条题记的释文、窟号与龛位均按本地稿件呈现；来源链接仅在合作机构登记主机范围内可导航，
          内嵌预览由构建期白名单模型生成，不执行稿件中的脚本、表单或跳转片段。
        </p>

        <section className="toolbar" aria-label="题记检索与筛选">
          <div className="search-field">
            <label className="sr-only" htmlFor="inscription-search" style={{ position: 'absolute', width: 1, height: 1, overflow: 'hidden', clip: 'rect(0 0 0 0)' }}>
              按编号、窟号、龛位或正文检索
            </label>
            <input
              id="inscription-search"
              className="search-input"
              type="search"
              value={query}
              placeholder="检索编号（如 TJ-0042）、窟号、龛位或释文"
              onChange={(event) => setQuery(event.target.value)}
              data-testid="search-input"
              autoComplete="off"
            />
          </div>
          <select
            className="filter-select"
            aria-label="按来源与预览状态筛选"
            value={filter}
            onChange={(event) => setFilter(event.target.value as FilterKey)}
            data-testid="filter-select"
          >
            {FILTER_OPTIONS.map((option) => <option key={option.value} value={option.value}>{option.label}</option>)}
          </select>
          <div className="toolbar-actions">
            <button
              type="button"
              className="button"
              onClick={() => { setQuery(''); setFilter('all'); }}
              data-testid="reset-filters"
            >
              清除筛选
            </button>
          </div>
        </section>

        <section className="stats-row" aria-label="语料边界统计">
          <span className="chip">题记 <strong>{counts.total}</strong></span>
          <span className="chip">合法来源 <strong>{counts.validSource}</strong></span>
          <span className="chip">拦截来源 <strong>{counts.invalidSource}</strong></span>
          <span className="chip">无来源 <strong>{counts.missingSource}</strong></span>
          <span className="chip">预览可呈现 <strong>{counts.allowedPreview}</strong></span>
          <span className="chip">预览受限 <strong>{counts.restrictedPreview}</strong></span>
          <span className="chip">无预览区 <strong>{counts.absentPreview}</strong></span>
          <span className="chip">空正文 <strong>{counts.emptyBody}</strong></span>
        </section>

        {loadError ? (
          <section className="error-panel" role="alert" data-testid="load-error">
            <h2>本地题记数据载入失败</h2>
            <p>{loadError}</p>
            <button type="button" className="button button-primary" onClick={() => setReloadToken((value) => value + 1)}>重新载入</button>
          </section>
        ) : records === null ? (
          <section className="loading-grid" aria-label="正在载入题记" data-testid="loading-skeleton">
            {Array.from({ length: 6 }, (_, index) => (
              <div className="skeleton-card" key={index} aria-hidden="true">
                <div className="skeleton-bar w-30" />
                <div className="skeleton-bar w-70" />
                <div className="skeleton-bar w-90" />
                <div className="skeleton-bar w-90" />
                <div className="skeleton-bar w-45" />
              </div>
            ))}
          </section>
        ) : filteredRecords.length === 0 ? (
          <section className="empty-result" data-testid="empty-result">
            <h2>没有符合条件的题记</h2>
            <p>请更换编号、窟号、龛位关键词，或清除筛选条件。</p>
          </section>
        ) : (
          <>
            <div className="list-meta">
              <span data-testid="result-count">当前显示 {pageRecords.length} 条 · 匹配 {filteredRecords.length} 条</span>
              <span>第 {safePage} / {pageCount} 页</span>
            </div>
            <section className="inscription-list" aria-label="题记列表" data-testid="inscription-list">
              {pageRecords.map((record) => (
                <InscriptionCard
                  key={record.id}
                  record={record}
                  expanded={expandedId === record.id}
                  onToggle={toggleRecord}
                />
              ))}
            </section>
            <nav className="pagination" aria-label="题记分页" data-testid="pagination">
              <button type="button" className="page-button" onClick={() => goToPage(safePage - 1)} disabled={safePage === 1}>上一页</button>
              {pageNumbers.map((number, index) => {
                const previous = pageNumbers[index - 1];
                const gap = previous !== undefined && number - previous > 1;
                return (
                  <span key={number} style={{ display: 'contents' }}>
                    {gap ? <span className="pagination-info">…</span> : null}
                    <button
                      type="button"
                      className="page-button"
                      aria-current={number === safePage ? 'page' : undefined}
                      onClick={() => goToPage(number)}
                    >
                      {number}
                    </button>
                  </span>
                );
              })}
              <button type="button" className="page-button" onClick={() => goToPage(safePage + 1)} disabled={safePage === pageCount}>下一页</button>
            </nav>
          </>
        )}
      </main>

      <footer className="site-footer">
        <p>石窟寺数字化小组 · 对外只读注释页 · 数据与预览策略均在本地构建产物中固化，不依赖外部账号或线上站点。</p>
      </footer>
    </>
  );
}
