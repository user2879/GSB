import type { InscriptionRecord } from '../domain/inscription';
import { SourceField } from './SourceField';
import { PreviewPanel } from './PreviewPanel';

interface InscriptionCardProps {
  record: InscriptionRecord;
  expanded: boolean;
  onToggle: (id: string) => void;
}

function sourceBadge(record: InscriptionRecord) {
  if (record.source.status === 'valid') {
    return <span className="badge badge-valid" data-testid="source-badge">登记来源可用</span>;
  }
  if (record.source.status === 'missing') {
    return <span className="badge badge-missing">无来源</span>;
  }
  return <span className="badge badge-invalid">来源已拦截</span>;
}

function previewBadge(record: InscriptionRecord) {
  if (record.preview.decision === 'allowed') {
    return <span className="badge badge-preview-allowed">预览可呈现</span>;
  }
  if (record.preview.decision === 'restricted') {
    return <span className="badge badge-preview-restricted">预览受限</span>;
  }
  return <span className="badge badge-preview-absent">无预览区</span>;
}

export function InscriptionCard({ record, expanded, onToggle }: InscriptionCardProps) {
  const previewState = record.preview.decision;
  const toggleClass = previewState === 'restricted'
    ? 'preview-toggle is-restricted'
    : previewState === 'absent'
      ? 'preview-toggle is-absent'
      : 'preview-toggle';
  const toggleLabel = expanded
    ? '收起预览区'
    : previewState === 'allowed'
      ? '展开内嵌预览'
      : previewState === 'restricted'
        ? '查看受限结论'
        : '查看无预览结论';

  return (
    <article
      className="inscription-card"
      data-inscription-id={record.id}
      data-preview-decision={previewState}
      data-source-status={record.source.status}
      data-testid="inscription-card"
    >
      <div className="card-top">
        <div className="card-heading">
          <div className="id-line">
            <span className="record-id" data-testid="record-id">{record.id}</span>
            {sourceBadge(record)}
            {previewBadge(record)}
          </div>
          <h2 className="cave-title" data-testid="cave-title">{record.cave.name}</h2>
          <p className="niche-title" data-testid="niche-title">
            龛位标识：{record.niche.code} · {record.niche.label}
          </p>
        </div>
        <button
          type="button"
          className={toggleClass}
          aria-expanded={expanded}
          aria-controls={`preview-slot-${record.id}`}
          onClick={() => onToggle(record.id)}
          data-testid="preview-toggle"
        >
          {toggleLabel}
        </button>
      </div>

      {record.body.length > 0 ? (
        <p className="transcription" data-testid="transcription">{record.body}</p>
      ) : (
        <div className="empty-body" data-testid="empty-body">释文正文为空：稿件未提供可展示正文，页面不补写、不借用预览内容。</div>
      )}

      <div className="meta-grid">
        <div className="meta-item">
          <span className="meta-label">窟号标识</span>
          <span className="meta-value" data-testid="cave-code">{record.cave.code}（{record.cave.region}）</span>
        </div>
        <div className="meta-item">
          <span className="meta-label">龛位编号</span>
          <span className="meta-value" data-testid="niche-code">{record.niche.code}</span>
        </div>
        <div className="meta-item">
          <span className="meta-label">拓片来源链接</span>
          <SourceField record={record} />
        </div>
        <div className="meta-item">
          <span className="meta-label">正文归属</span>
          <span className="meta-value" data-testid="body-owner">{record.bodyOwnership.ownerName} · {record.bodyOwnership.custodian}</span>
        </div>
      </div>

      {expanded ? (
        <div className="preview-slot" id={`preview-slot-${record.id}`}>
          <PreviewPanel record={record} />
        </div>
      ) : null}
    </article>
  );
}
