import { SOURCE_LABEL } from '../../core/policy';
import type { DotBlock, ResolvedCell } from '../../core/types';
import { DotGlyph } from './DotGlyph';

interface CellViewProps {
  cell: ResolvedCell;
  dotById: Map<string, DotBlock>;
  selected: boolean;
  firstContent: boolean;
  onSelect: (key: string) => void;
}

function AnnotationStrip({ annotationId, code, summary, orphan }: {
  annotationId: string;
  code: string;
  summary: string;
  orphan: boolean;
}) {
  return (
    <div className="ann-strip" data-annotation-id={annotationId}>
      <div className="ann-strip-head">
        <span className="ann-code" data-annotation-code={code}>{code}</span>
        {orphan ? <span className="orphan-flag">无单元格批注</span> : null}
      </div>
      <p className="ann-summary" data-annotation-summary={summary}>{summary}</p>
    </div>
  );
}

export function CellView({ cell, dotById, selected, firstContent, onSelect }: CellViewProps) {
  const classes = ['cell'];
  if (cell.rowSpan > 1 || cell.colSpan > 1) classes.push('cell-merged');
  if (cell.empty) classes.push('cell-empty');
  if (cell.conflicts.length > 0) classes.push('cell-conflict');
  if (selected) classes.push('cell-selected');

  const spanLabel = cell.rowSpan > 1 || cell.colSpan > 1
    ? `跨${cell.rowSpan}行×${cell.colSpan}列`
    : null;
  const orphanCell = cell.annotations.length > 0 && !cell.unit;

  return (
    <div
      className={classes.join(' ')}
      data-cell-key={cell.key}
      data-row={cell.row}
      data-col={cell.col}
      data-covers={cell.covers.join(';')}
      data-anchor={cell.hasDeclaration ? '1' : '0'}
      data-empty={cell.empty ? '1' : '0'}
      data-merged={cell.rowSpan > 1 || cell.colSpan > 1 ? '1' : '0'}
      data-conflict-count={cell.conflicts.length}
      data-repeat-count={cell.repeats.length}
      data-annotation-count={cell.annotations.length}
      {...(firstContent ? { 'data-first-content': '1' } : {})}
      style={{
        gridRow: `${cell.row} / span ${cell.rowSpan}`,
        gridColumn: `${cell.col} / span ${cell.colSpan}`,
      }}
      onClick={() => onSelect(cell.key)}
      role="gridcell"
      aria-label={`第 ${cell.row} 行第 ${cell.col} 列${cell.unit ? `，单元 ${cell.unit.unitId}` : '，空单元格'}`}
    >
      <div className="cell-head">
        <span className="cell-coord" data-coord-label={`R${cell.row}C${cell.col}`}>
          R{cell.row}·C{cell.col}
          {spanLabel ? <span className="merge-badge" data-merge-span={spanLabel}> {spanLabel}</span> : null}
        </span>
        <span className="cell-pins">
          {cell.annotations.map((annotation) => (
            <span key={annotation.annotationId} className="ann-pin" data-annotation-pin={annotation.annotationId} title={`${annotation.code}：${annotation.summary}`}>
              {annotation.code.replace(/^批注-?/, '批')}
            </span>
          ))}
        </span>
      </div>

      <div className="symbol-row">
        {cell.unit ? (
          <DotGlyph block={cell.unit} role="primary" />
        ) : (
          <span className="symbol-empty" data-symbol-empty="1">
            {cell.annotations.length > 0 ? '本格无单元' : '空单元格'}
          </span>
        )}
      </div>

      {cell.winner ? (
        <div
          className="cell-source"
          data-winner-decl={cell.winner.declId}
          data-winner-source={cell.winner.source}
          title={`采纳声明 ${cell.winner.declId}（${SOURCE_LABEL[cell.winner.source]}，seq ${cell.winner.seq}）；单元出处：${cell.unit?.origin ?? ''}`}
        >
          归属 {SOURCE_LABEL[cell.winner.source]} · {cell.winner.declId} · 单元 {cell.unit?.unitId ?? '—'}
        </div>
      ) : null}

      {cell.text ? (
        <div className="cell-text" data-cell-text={cell.text.textId}>
          <span className="cell-braille" data-braille-text={cell.text.braille}>{cell.text.braille}</span>
          <span className="cell-transcription" data-transcription={cell.text.transcription}>{cell.text.transcription}</span>
        </div>
      ) : null}

      {cell.annotations.map((annotation) => (
        <AnnotationStrip
          key={annotation.annotationId}
          annotationId={annotation.annotationId}
          code={annotation.code}
          summary={annotation.summary}
          orphan={orphanCell}
        />
      ))}

      {cell.conflicts.length > 0 ? (
        <div className="conflict-box" data-conflict-box="1">
          <div className="conflict-title">
            ⚠ 矛盾声明 {cell.conflicts.length} 条未采纳（本格仅呈现 {cell.winner?.declId} 的归属）
          </div>
          {cell.conflicts.map((decl) => {
            const rivalBlock = decl.unitId ? dotById.get(decl.unitId) ?? null : null;
            return (
              <div className="conflict-item" key={decl.declId} data-conflict-decl-id={decl.declId} data-conflict-source={decl.source}>
                {rivalBlock ? <DotGlyph block={rivalBlock} role="conflict" /> : null}
                <span className="conflict-text">
                  未采纳 {decl.declId}（{SOURCE_LABEL[decl.source]}，seq {decl.seq}）
                  {decl.unitId ? ` · 候选单元 ${decl.unitId}` : ''}
                  {decl.note ? ` · ${decl.note}` : ''}
                </span>
              </div>
            );
          })}
        </div>
      ) : null}

      {cell.repeats.length > 0 ? (
        <div className="repeat-box" data-repeat-box="1">
          重复一致登记 {cell.repeats.length} 条：
          {cell.repeats.map((decl) => `${decl.declId}(${SOURCE_LABEL[decl.source]})`).join('、')}
        </div>
      ) : null}
    </div>
  );
}
