import { useEffect, useMemo, useState } from 'react';
import type {
  CorpusDataset,
  HostRegistryPublic,
  InscriptionRecord,
  ReleaseScope
} from '../domain/inscription';
import {
  PERMISSION_LABELS,
  PREVIEW_REASON_LABELS,
  SOURCE_REASON_LABELS,
  reasonLabel
} from '../domain/labels';

type AdminTab = 'query' | 'review' | 'scope';
type ReviewStatus = 'pending' | 'verified' | 'issue';

interface ReviewEntry {
  status: ReviewStatus;
  note: string;
  updatedAt: string;
}

type ReviewMap = Record<string, ReviewEntry>;

const REVIEW_STORAGE_KEY = 'grotto-admin-review-v1';
const REVIEW_PAGE_SIZE = 12;

function loadReviewMap(): ReviewMap {
  try {
    const parsed = JSON.parse(localStorage.getItem(REVIEW_STORAGE_KEY) ?? '{}') as ReviewMap;
    return parsed && typeof parsed === 'object' ? parsed : {};
  } catch {
    return {};
  }
}

function decisionBadge(record: InscriptionRecord) {
  if (record.preview.decision === 'allowed') {
    return <span className="badge badge-preview-allowed" data-testid="admin-preview-decision">有预览 · 安全呈现</span>;
  }
  if (record.preview.decision === 'restricted') {
    return <span className="badge badge-preview-restricted" data-testid="admin-preview-decision">有预览 · 受限未呈现</span>;
  }
  return <span className="badge badge-preview-absent" data-testid="admin-preview-decision">无预览文档</span>;
}

function PermissionMatrix({ record }: { record: InscriptionRecord }) {
  return (
    <div className="table-scroll">
      <table className="matrix-table" data-testid="permission-matrix">
        <thead>
          <tr><th scope="col">权限项</th><th scope="col">构建后实际结论</th><th scope="col">公开页实现</th></tr>
        </thead>
        <tbody>
          {PERMISSION_LABELS.map((item) => {
            const value = record.preview.permissions[item.key as keyof typeof record.preview.permissions];
            const implementation =
              item.key === 'iframeEmbedding'
                ? '不使用 iframe 或 srcdoc，原始 HTML 不进入运行时'
                : item.key === 'externalResourceRequest'
                  ? '仅引用范围声明内的本地 SVG 原件'
                  : '原始脚本/表单/事件/跳转片段在构建期移除，React 文本与白名单块渲染';
            return (
              <tr key={item.key}>
                <th scope="row">{item.label}</th>
                <td><code>{value}</code></td>
                <td>{implementation}</td>
              </tr>
            );
          })}
        </tbody>
      </table>
    </div>
  );
}

function AdminQueryPanel({ records }: { records: InscriptionRecord[] }) {
  const [input, setInput] = useState('TJ-0042');
  const [activeId, setActiveId] = useState('TJ-0042');
  const record = records.find((item) => item.id === activeId) ?? null;
  const suggestions = useMemo(() => {
    const keyword = input.trim().toUpperCase();
    if (!keyword) return [];
    return records
      .filter((item) => item.id.toUpperCase().includes(keyword) || item.cave.code.toUpperCase().includes(keyword))
      .slice(0, 8);
  }, [input, records]);

  const submitQuery = (event: React.FormEvent) => {
    event.preventDefault();
    setActiveId(input.trim().toUpperCase());
  };

  return (
    <section className="admin-panel" aria-label="题记编号核查">
      <div className="admin-card">
        <h2>按题记编号核查预览权限与归属</h2>
        <form className="query-form" onSubmit={submitQuery} data-testid="admin-query-form">
          <input
            className="text-input"
            value={input}
            onChange={(event) => setInput(event.target.value)}
            placeholder="输入完整编号，例如 TJ-0042"
            aria-label="题记编号"
            data-testid="admin-query-input"
            autoComplete="off"
          />
          <button type="submit" className="button button-primary" data-testid="admin-query-button">查询结论</button>
        </form>
        {suggestions.length > 0 && input.trim().length > 0 && (
          <div className="stats-row" style={{ marginBottom: 0 }}>
            {suggestions.map((item) => (
              <button
                key={item.id}
                type="button"
                className="chip"
                onClick={() => { setInput(item.id); setActiveId(item.id); }}
              >
                {item.id} · {item.cave.code}
              </button>
            ))}
          </div>
        )}
      </div>

      {!record ? (
        <div className="admin-card error-panel" data-testid="admin-not-found">
          <h2>未找到编号 {activeId}</h2>
          <p>请使用语料中的完整编号；编号区分前缀但输入会按大写规范化。</p>
        </div>
      ) : (
        <div className="admin-card" data-testid="admin-result" data-record-id={record.id}>
          <div className="preview-head" style={{ marginBottom: 14 }}>
            <div>
              <h2 style={{ marginBottom: 6 }}>{record.id} · {record.cave.name}</h2>
              <p className="niche-title">{record.niche.code} · {record.niche.label}</p>
            </div>
            {decisionBadge(record)}
          </div>

          <div className="admin-detail-grid">
            <section className="detail-section">
              <h3>公开页实际呈现一致性</h3>
              <dl className="detail-list">
                <div className="detail-row"><dt>释文长度</dt><dd data-testid="admin-body-length">{record.body.length} 字符</dd></div>
                <div className="detail-row"><dt>窟号标识</dt><dd>{record.cave.code} / {record.cave.name}</dd></div>
                <div className="detail-row"><dt>龛位标识</dt><dd>{record.niche.code} / {record.niche.label}</dd></div>
                <div className="detail-row"><dt>来源结论</dt><dd>{record.source.status} · {record.source.reasonCodes.map((code) => reasonLabel(code, SOURCE_REASON_LABELS)).join('；')}</dd></div>
                <div className="detail-row"><dt>公开链接</dt><dd><code data-testid="admin-source-href">{record.source.href ?? '无可用 href'}</code></dd></div>
                <div className="detail-row"><dt>预览结论</dt><dd data-testid="admin-preview-decision-text">{record.preview.decision}</dd></div>
              </dl>
              <a
                className="button button-primary"
                style={{ marginTop: 12 }}
                href={`./index.html?id=${encodeURIComponent(record.id)}&open=1`}
                target="_blank"
                rel="noopener noreferrer"
                data-testid="admin-open-public"
              >
                在公开页打开该条
              </a>
            </section>

            <section className="detail-section">
              <h3>正文归属</h3>
              <dl className="detail-list">
                <div className="detail-row"><dt>归属机构</dt><dd data-testid="admin-body-owner">{record.bodyOwnership.ownerName}（{record.bodyOwnership.ownerId}）</dd></div>
                <div className="detail-row"><dt>校对责任组</dt><dd>{record.bodyOwnership.custodian}</dd></div>
                <div className="detail-row"><dt>稿件状态</dt><dd>{record.bodyOwnership.transcriptionStatus}</dd></div>
                <div className="detail-row"><dt>报送机构</dt><dd>{record.submissionInstitution.institutionName} · {record.submissionInstitution.submissionDesk}</dd></div>
                <div className="detail-row"><dt>批次/时间</dt><dd>{record.batchId} · {record.receivedAt}</dd></div>
              </dl>
            </section>

            <section className="detail-section">
              <h3>来源链接归属</h3>
              <dl className="detail-list">
                <div className="detail-row"><dt>登记主机</dt><dd>{record.source.host ?? '—'}</dd></div>
                <div className="detail-row"><dt>登记机构</dt><dd>{record.source.registryEntry?.institutionName ?? '未登记，不授予导航权'}</dd></div>
                <div className="detail-row"><dt>声明报送方</dt><dd>{record.sourceOwnership.declaredByInstitutionId}</dd></div>
                <div className="detail-row"><dt>原始声明值</dt><dd><code>{record.source.raw ?? 'null'}</code></dd></div>
                <div className="detail-row"><dt>导航权限</dt><dd data-testid="admin-source-navigation">{record.source.safeForNavigation ? '允许，渲染为可用链接' : '拒绝，仅显示文本与原因'}</dd></div>
              </dl>
            </section>

            <section className="detail-section">
              <h3>预览判定依据</h3>
              <dl className="detail-list">
                <div className="detail-row"><dt>结论码</dt><dd>{record.preview.reasonCodes.join(', ')}</dd></div>
                <div className="detail-row"><dt>说明</dt><dd>{record.preview.reasonCodes.map((code) => reasonLabel(code, PREVIEW_REASON_LABELS)).join('；')}</dd></div>
                <div className="detail-row"><dt>安全块</dt><dd>{record.preview.evidence.safeBlockCount} 个</dd></div>
                <div className="detail-row"><dt>危险信号</dt><dd data-testid="admin-evidence">{JSON.stringify(record.preview.evidence)}</dd></div>
              </dl>
            </section>

            <section className="detail-section full">
              <h3>内嵌预览区实际权限矩阵</h3>
              <PermissionMatrix record={record} />
            </section>

            <section className="detail-section full">
              <h3>释文正文（与公开页同一数据集）</h3>
              <pre className="body-preview" data-testid="admin-body-text">{record.body || '（空正文）'}</pre>
            </section>
          </div>
        </div>
      )}
    </section>
  );
}

function ReviewQueue({ records }: { records: InscriptionRecord[] }) {
  const [reviews, setReviews] = useState<ReviewMap>(loadReviewMap);
  const [search, setSearch] = useState('');
  const [statusFilter, setStatusFilter] = useState<'all' | ReviewStatus>('all');
  const [page, setPage] = useState(1);
  const [savedFlash, setSavedFlash] = useState(false);

  useEffect(() => {
    try {
      localStorage.setItem(REVIEW_STORAGE_KEY, JSON.stringify(reviews));
    } catch {
      // 浏览器禁用本地存储时仍保留当前会话内的核对结果。
    }
  }, [reviews]);

  const filtered = useMemo(() => {
    const keyword = search.trim().toLowerCase();
    return records.filter((record) => {
      const review = reviews[record.id];
      if (statusFilter !== 'all' && (review?.status ?? 'pending') !== statusFilter) return false;
      if (!keyword) return true;
      return [record.id, record.cave.code, record.cave.name, record.niche.label].join('\n').toLowerCase().includes(keyword);
    });
  }, [records, reviews, search, statusFilter]);

  const pageCount = Math.max(1, Math.ceil(filtered.length / REVIEW_PAGE_SIZE));
  const safePage = Math.min(page, pageCount);
  const pageRecords = filtered.slice((safePage - 1) * REVIEW_PAGE_SIZE, safePage * REVIEW_PAGE_SIZE);
  const reviewedCount = Object.keys(reviews).length;

  const updateReview = (id: string, patch: Partial<ReviewEntry>) => {
    setReviews((current) => {
      const previous = current[id] ?? { status: 'pending' as ReviewStatus, note: '' };
      return {
        ...current,
        [id]: { ...previous, ...patch, updatedAt: new Date().toISOString() }
      };
    });
    setSavedFlash(true);
    window.setTimeout(() => setSavedFlash(false), 900);
  };

  const exportReviews = () => {
    const payload = { exportedAt: new Date().toISOString(), storageKey: REVIEW_STORAGE_KEY, reviews };
    const url = URL.createObjectURL(new Blob([JSON.stringify(payload, null, 2)], { type: 'application/json' }));
    const anchor = document.createElement('a');
    anchor.href = url;
    anchor.download = 'grotto-admin-reviews.json';
    document.body.appendChild(anchor);
    anchor.click();
    anchor.remove();
    window.setTimeout(() => URL.revokeObjectURL(url), 1000);
  };

  return (
    <section className="admin-panel">
      <div className="admin-card">
        <h2>稿件核对编辑队列（本机保存）</h2>
        <p className="intro" style={{ marginBottom: 12 }}>
          这里用于管理员核对稿件与内部资料；核对状态和备注保存在当前浏览器 localStorage，不会改写公开只读数据集。
        </p>
        <div className="toolbar review-toolbar">
          <input className="text-input" value={search} onChange={(event) => { setSearch(event.target.value); setPage(1); }} placeholder="搜索编号或窟龛" aria-label="核对队列搜索" />
          <select className="review-select" value={statusFilter} onChange={(event) => { setStatusFilter(event.target.value as 'all' | ReviewStatus); setPage(1); }} aria-label="核对状态筛选">
            <option value="all">全部状态</option>
            <option value="pending">待核对</option>
            <option value="verified">核对通过</option>
            <option value="issue">标记问题</option>
          </select>
          <button type="button" className="button" onClick={exportReviews}>导出核对 JSON</button>
          <button type="button" className="button" onClick={() => setReviews({})}>清空本机记录</button>
        </div>
        <p className="saved-note" style={{ marginTop: 10 }} data-testid="review-save-state">
          已记录 {reviewedCount} 条核对结果{savedFlash ? ' · 已写入本机' : ''}
        </p>
      </div>

      <div className="admin-card" data-testid="review-queue">
        {pageRecords.map((record) => {
          const review = reviews[record.id];
          const status: ReviewStatus = review?.status ?? 'pending';
          return (
            <div className="review-form-row" key={record.id} data-review-id={record.id}>
              <div>
                <div className="review-id">{record.id}</div>
                <div style={{ fontSize: 12.5, color: 'var(--muted)' }}>{record.cave.name} · {record.niche.code}</div>
              </div>
              <select
                className="review-select"
                value={status}
                aria-label={`${record.id} 核对状态`}
                onChange={(event) => updateReview(record.id, { status: event.target.value as ReviewStatus })}
              >
                <option value="pending">待核对</option>
                <option value="verified">核对通过</option>
                <option value="issue">标记问题</option>
              </select>
              <textarea
                className="text-area"
                value={review?.note ?? ''}
                aria-label={`${record.id} 核对备注`}
                placeholder="记录与内部资料核对结果、问题编号或待补材料"
                onChange={(event) => updateReview(record.id, { note: event.target.value })}
              />
              <span className="saved-note">{review ? '已保存' : '待编辑'}</span>
            </div>
          );
        })}
        <nav className="pagination" aria-label="核对队列分页">
          <button type="button" className="page-button" disabled={safePage === 1} onClick={() => setPage(safePage - 1)}>上一页</button>
          <span className="pagination-info">第 {safePage} / {pageCount} 页 · 匹配 {filtered.length} 条</span>
          <button type="button" className="page-button" disabled={safePage === pageCount} onClick={() => setPage(safePage + 1)}>下一页</button>
        </nav>
      </div>
    </section>
  );
}

function ScopePanel({ scope, registry }: { scope: ReleaseScope | null; registry: HostRegistryPublic | null }) {
  if (!scope || !registry) {
    return <div className="admin-card loading-grid"><div className="skeleton-card"><div className="skeleton-bar w-70" /><div className="skeleton-bar w-90" /></div></div>;
  }
  return (
    <section className="admin-panel" data-testid="scope-panel">
      <div className="scope-grid">
        <div className="stat-card"><span className="stat-number">{scope.publicResourceCount}</span><span className="stat-label">声明为公开范围的 SVG 原件</span></div>
        <div className="stat-card"><span className="stat-number">{scope.restrictedResourceCount}</span><span className="stat-label">内部预览/调试范围资源（不进入公开产物）</span></div>
        <div className="stat-card"><span className="stat-number">{registry.hosts.length}</span><span className="stat-label">登记合作机构主机</span></div>
      </div>
      <div className="admin-card">
        <h2>公开范围内原件可访问清单</h2>
        <p className="intro">构建审计会逐项检查这些路径是否存在于 `dist` 且 SHA-256 与范围声明一致；内部条目地址、构建机目录和 source map 不写入公开摘要。</p>
        <div className="table-scroll">
          <table className="matrix-table">
            <thead><tr><th>资源 ID</th><th>公开路径</th><th>字节</th><th>SHA-256 前缀</th></tr></thead>
            <tbody>
              {scope.publicResources.map((resource) => (
                <tr key={resource.id} data-public-resource={resource.id}>
                  <td><code>{resource.id}</code></td>
                  <td><code>{resource.publicPath}</code></td>
                  <td>{resource.bytes}</td>
                  <td><code>{resource.sha256?.slice(0, 16) ?? '—'}</code></td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      </div>
      <div className="admin-card">
        <h2>合作机构主机登记清单</h2>
        <div className="table-scroll">
          <table className="matrix-table">
            <thead><tr><th>机构</th><th>登记主机</th><th>协议</th></tr></thead>
            <tbody>
              {registry.hosts.map((host) => (
                <tr key={host.host}><td>{host.institutionName}（{host.institutionId}）</td><td><code>{host.host}</code></td><td>{host.schemes.join(', ')}</td></tr>
              ))}
            </tbody>
          </table>
        </div>
      </div>
    </section>
  );
}

export function AdminApp() {
  const [records, setRecords] = useState<InscriptionRecord[] | null>(null);
  const [scope, setScope] = useState<ReleaseScope | null>(null);
  const [registry, setRegistry] = useState<HostRegistryPublic | null>(null);
  const [tab, setTab] = useState<AdminTab>('query');
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    Promise.all([
      fetch(new URL('data/inscriptions.json', document.baseURI)).then((response) => {
        if (!response.ok) throw new Error(`inscriptions HTTP ${response.status}`);
        return response.json() as Promise<CorpusDataset>;
      }),
      fetch(new URL('data/release-scope.json', document.baseURI)).then((response) => {
        if (!response.ok) throw new Error(`scope HTTP ${response.status}`);
        return response.json() as Promise<ReleaseScope>;
      }),
      fetch(new URL('data/host-allowlist.json', document.baseURI)).then((response) => {
        if (!response.ok) throw new Error(`registry HTTP ${response.status}`);
        return response.json() as Promise<HostRegistryPublic>;
      })
    ])
      .then(([dataset, scopeData, registryData]) => {
        setRecords(dataset.records);
        setScope(scopeData);
        setRegistry(registryData);
        window.dispatchEvent(new CustomEvent('grotto:admin-ready', { detail: { count: dataset.count } }));
      })
      .catch((caught: unknown) => setError(caught instanceof Error ? caught.message : '管理员数据加载失败'));
  }, []);

  return (
    <>
      <header className="site-header">
        <div className="header-inner">
          <div className="brand">
            <span className="brand-seal" aria-hidden="true">核</span>
            <div className="brand-text">
              <h1 className="brand-title">石窟寺题记管理员核对台</h1>
              <p className="brand-subtitle">编号权限结论 · 正文与来源归属 · 稿件核对 · 公开范围</p>
            </div>
          </div>
          <nav className="header-nav" aria-label="站点入口">
            <a className="nav-link" href="./index.html" data-testid="public-entry">返回公开页</a>
          </nav>
        </div>
      </header>
      <main className="page">
        <div className="admin-tabs" role="tablist" aria-label="管理员功能">
          <button type="button" className="tab-button" role="tab" aria-selected={tab === 'query'} onClick={() => setTab('query')} data-testid="tab-query">编号核查</button>
          <button type="button" className="tab-button" role="tab" aria-selected={tab === 'review'} onClick={() => setTab('review')} data-testid="tab-review">稿件编辑队列</button>
          <button type="button" className="tab-button" role="tab" aria-selected={tab === 'scope'} onClick={() => setTab('scope')} data-testid="tab-scope">发布范围</button>
        </div>
        {error ? (
          <section className="error-panel" role="alert"><h2>管理员数据加载失败</h2><p>{error}</p></section>
        ) : records === null ? (
          <section className="loading-grid" aria-label="正在载入管理员数据" data-testid="admin-loading">
            {Array.from({ length: 4 }, (_, index) => <div className="skeleton-card" key={index}><div className="skeleton-bar w-70" /><div className="skeleton-bar w-90" /><div className="skeleton-bar w-45" /></div>)}
          </section>
        ) : tab === 'query' ? (
          <AdminQueryPanel records={records} />
        ) : tab === 'review' ? (
          <ReviewQueue records={records} />
        ) : (
          <ScopePanel scope={scope} registry={registry} />
        )}
      </main>
      <footer className="site-footer">
        <p>管理员入口仅用于核对；公开托管产物不包含内部预览地址、构建机目录或调试映射。</p>
      </footer>
    </>
  );
}
