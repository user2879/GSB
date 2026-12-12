import type { InscriptionRecord } from '../domain/inscription';
import { PREVIEW_REASON_LABELS, reasonLabel, SOURCE_REASON_LABELS } from '../domain/labels';
import { PermissionChips } from '../components/PermissionChips';

interface PreviewPanelProps {
  record: InscriptionRecord;
}

export function PreviewPanel({ record }: PreviewPanelProps) {
  const preview = record.preview;

  if (preview.decision === 'absent') {
    return (
      <section className="status-panel status-absent" data-testid="preview-absent" aria-label="无内嵌预览">
        <h4 className="status-title">本条题记本来就没有内嵌预览区</h4>
        <p className="status-text">
          本地稿件中不存在预览文档，因此公开页不生成预览内容。该结论与“存在预览但因内部范围受限”不同。
        </p>
        <PermissionChips permissions={preview.permissions} state="absent" />
      </section>
    );
  }

  if (preview.decision === 'restricted') {
    return (
      <section className="status-panel status-restricted" data-testid="preview-restricted" aria-label="预览受限">
        <h4 className="status-title">预览文档存在，但按内部预览范围声明受限，未呈现内容</h4>
        <p className="status-text">
          限制依据：{preview.reasonCodes.map((code) => reasonLabel(code, PREVIEW_REASON_LABELS)).join('；')}。
          公开产物只保留编号、归属和结论，不输出内部条目地址、调试映射或未公开示意资源。
        </p>
        <PermissionChips permissions={preview.permissions} state="restricted" />
      </section>
    );
  }

  return (
    <section className="preview-panel-inner" data-testid="preview-allowed" aria-label="安全内嵌预览">
      <div className="preview-head">
        <h4 className="preview-title">{preview.title ?? record.cave.name}</h4>
        <span className="badge badge-preview-allowed">安全结构预览</span>
      </div>
      <div className="preview-body">
        {preview.blocks.map((block) => {
          if (block.type === 'heading') {
            return <h5 className="preview-block-heading" key={block.id}>{block.text}</h5>;
          }
          if (block.type === 'paragraph') {
            return <p className="preview-block-paragraph" key={block.id}>{block.text}</p>;
          }
          if (block.type === 'list') {
            return (
              <ul className="preview-block-list" key={block.id}>
                {block.items?.map((item, itemIndex) => <li key={`${block.id}-${itemIndex}`}>{item}</li>)}
              </ul>
            );
          }
          return (
            <figure className="figure-block" key={block.id}>
              <img src={block.src} alt={block.alt ?? ''} width={360} height={240} loading="lazy" decoding="async" />
              {block.caption ? <figcaption>{block.caption}</figcaption> : null}
            </figure>
          );
        })}
      </div>
      <div className="preview-actions">
        {record.source.status === 'valid' && record.source.href ? (
          <a className="preview-source-button" href={record.source.href} data-testid="preview-source-link">
            来源跳转 · {record.source.host}
          </a>
        ) : record.source.status === 'missing' ? (
          <span className="preview-source-disabled">暂无登记来源可跳转</span>
        ) : (
          <span className="preview-source-disabled" title={record.source.reasonCodes.map((code) => reasonLabel(code, SOURCE_REASON_LABELS)).join('；')}>
            来源跳转已阻断 · {record.source.reasonCodes[0] ? reasonLabel(record.source.reasonCodes[0], SOURCE_REASON_LABELS) : '链接不合规'}
          </span>
        )}
        <p className="security-note">
          运行时只渲染构建期白名单结构；脚本、表单提交、父页写入、顶层跳转和弹窗的实际发生数均为 0。
        </p>
      </div>
    </section>
  );
}
