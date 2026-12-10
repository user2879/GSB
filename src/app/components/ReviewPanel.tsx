import { SOURCE_LABEL } from '../../core/policy';
import type { ResolvedManuscript } from '../../core/types';
import { DotGlyph } from './DotGlyph';

interface ReviewPanelProps {
  resolved: ResolvedManuscript;
  selectedKey: string | null;
  dotById: Map<string, import('../../core/types').DotBlock>;
}

export function ReviewPanel({ resolved, selectedKey, dotById }: ReviewPanelProps) {
  const selected = (selectedKey ? resolved.cellByKey[selectedKey] : null) ?? resolved.cells[0] ?? null;

  return (
    <section className="review-section" aria-label="逐格出处台账">
      <div className="panel" data-declaration-timeline-panel="1">
        <h2>选中格的声明出处（{selected ? `R${selected.row}·C${selected.col} / ${selected.key}` : '—'}）</h2>
        {selected ? (
          <div className="decl-timeline">
            {selected.groupDecls.length === 0 ? (
              <div className="decl-row">
                <div className="decl-head"><span>该坐标无行列声明</span></div>
                <div className="decl-detail">
                  这是校对稿网格中的保留空格；{selected.annotations.length > 0 ? '批注按显式坐标挂接在本格。' : '本格没有单元、文字或批注。'}
                </div>
              </div>
            ) : (
              [...selected.groupDecls]
                .sort((a, b) => b.seq - a.seq)
                .map((decl) => {
                  const isWinner = selected.winner?.declId === decl.declId;
                  const isRepeat = selected.repeats.some((item) => item.declId === decl.declId);
                  const cls = isWinner ? 'decl-row-winner' : isRepeat ? 'decl-row-repeat' : 'decl-row-loser';
                  const block = decl.unitId ? dotById.get(decl.unitId) ?? null : null;
                  return (
                    <div
                      key={decl.declId}
                      className={`decl-row ${cls}`}
                      data-timeline-decl={decl.declId}
                      data-timeline-role={isWinner ? 'winner' : isRepeat ? 'repeat' : 'conflict'}
                    >
                      <div className="decl-head">
                        <span>{decl.declId} · {SOURCE_LABEL[decl.source]} · seq {decl.seq}</span>
                        <span>{isWinner ? '✔ 采纳归属' : isRepeat ? '一致重复' : '✖ 矛盾未采纳'}</span>
                      </div>
                      <div className="decl-detail">
                        坐标 R{decl.row}·C{decl.col}
                        {decl.rowspan || decl.colspan ? `，跨度 ${decl.rowspan ?? 1} 行 × ${decl.colspan ?? 1} 列` : ''}
                        {decl.unitId ? `；单元 ${decl.unitId}` : ''}
                        {decl.textId ? `；文字 ${decl.textId}` : ''}
                        {decl.annotationIds?.length ? `；批注 ${decl.annotationIds.join('、')}` : ''}
                        {decl.note ? `；${decl.note}` : ''}
                      </div>
                      {block ? (
                        <div style={{ marginTop: 4 }}>
                          <DotGlyph block={block} role="ledger" />
                        </div>
                      ) : null}
                    </div>
                  );
                })
            )}
            {selected.annotations.length > 0 ? (
              <div className="decl-row">
                <div className="decl-head"><span>本格批注挂接（{selected.annotations.length}）</span></div>
                {selected.annotations.map((annotation) => (
                  <div className="decl-detail" key={annotation.annotationId} data-panel-annotation={annotation.annotationId}>
                    {annotation.code}：{annotation.summary}
                  </div>
                ))}
              </div>
            ) : null}
          </div>
        ) : null}
      </div>

      <div className="panel">
        <h2>单元出处台账（{resolved.stats.unitCount} 个单元，每个仅一条采纳归属）</h2>
        <details open={false}>
          <summary style={{ cursor: 'pointer', fontSize: 12.5, color: 'var(--ink-soft)' }}>展开全部单元与归属位置</summary>
          <div className="ledger" style={{ marginTop: 8 }} data-unit-ledger="1">
            <table>
              <thead>
                <tr>
                  <th>字形</th>
                  <th>单元</th>
                  <th>点阵</th>
                  <th>采纳格</th>
                  <th>采纳声明来源</th>
                </tr>
              </thead>
              <tbody>
                {resolved.assignments.map((assignment) => {
                  const block = dotById.get(assignment.unitId);
                  return (
                    <tr key={assignment.unitId} data-ledger-unit={assignment.unitId}>
                      <td>{block ? <DotGlyph block={block} role="conflict" /> : null}</td>
                      <td>{assignment.unitId}</td>
                      <td>{block ? `${block.cellType}点 [${block.dots.join(',')}]` : '—'}</td>
                      <td data-ledger-cell={assignment.cellKey}>R{assignment.row}·C{assignment.col}</td>
                      <td className="wrap">{SOURCE_LABEL[assignment.source]} · {assignment.declId}</td>
                    </tr>
                  );
                })}
              </tbody>
            </table>
          </div>
        </details>
      </div>
    </section>
  );
}
