import { glyphSrc } from '../../core/public-resources';
import type { DotBlock } from '../../core/types';

export type DotGlyphRole = 'primary' | 'conflict' | 'ledger';

interface DotGlyphProps {
  block: DotBlock;
  role: DotGlyphRole;
}

export function DotGlyph({ block, role }: DotGlyphProps) {
  const src = glyphSrc(block.glyphPath);
  const className = role === 'primary'
    ? 'dot-glyph-primary'
    : role === 'conflict'
      ? 'conflict-glyph'
      : 'ledger-glyph';
  if (!src) {
    return (
      <span className="symbol-empty" data-glyph-blocked={block.glyphId}>
        字形未登记
      </span>
    );
  }
  return (
    <img
      className={className}
      src={src}
      alt={`${block.cellType}点阵单元 ${block.unitId}，点位 ${block.dots.join('、')}`}
      data-unit-id={block.unitId}
      data-glyph-id={block.glyphId}
      data-glyph-path={block.glyphPath}
      {...(role === 'primary'
        ? { 'data-primary-unit': block.unitId }
        : role === 'conflict'
          ? { 'data-conflict-unit': block.unitId }
          : { 'data-ledger-unit': block.unitId })}
      loading="eager"
      decoding="sync"
      draggable={false}
    />
  );
}
