import type { InscriptionRecord } from '../domain/inscription';
import { SOURCE_REASON_LABELS, reasonLabel } from '../domain/labels';

export function SourceField({ record }: { record: InscriptionRecord }) {
  const source = record.source;
  if (source.status === 'valid' && source.href) {
    return (
      <span className="meta-value">
        <a className="source-link" href={source.href} data-testid="source-link" rel="noreferrer">
          {source.href}
        </a>
        <span className="meta-value" style={{ marginTop: 4, fontWeight: 650, color: 'var(--valid)' }}>
          登记机构：{source.registryEntry?.institutionName ?? source.host}
        </span>
      </span>
    );
  }
  if (source.status === 'missing') {
    return (
      <span className="meta-value">
        <span className="source-blocked" data-testid="source-missing">无来源链接</span>
        <span className="raw-target">资料未提交 source URL</span>
      </span>
    );
  }
  return (
    <span className="meta-value">
      <span className="source-blocked" data-testid="source-invalid">
        不可导航 · {source.reasonCodes[0] ? reasonLabel(source.reasonCodes[0], SOURCE_REASON_LABELS) : '链接不合规'}
      </span>
      {source.raw ? <code className="raw-target" data-testid="source-raw">{source.raw}</code> : null}
    </span>
  );
}
