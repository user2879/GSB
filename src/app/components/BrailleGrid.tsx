import { useEffect, useRef } from 'react';
import { controller } from '../controller';
import type { DotBlock, ResolvedManuscript } from '../../core/types';
import { CellView } from './CellView';

interface BrailleGridProps {
  resolved: ResolvedManuscript;
  selectedKey: string | null;
  onSelect: (key: string) => void;
  dotById: Map<string, DotBlock>;
}

export function BrailleGrid({ resolved, selectedKey, onSelect, dotById }: BrailleGridProps) {
  const gridRef = useRef<HTMLDivElement | null>(null);
  const firstContentKey =
    resolved.cells.find((cell) => !cell.empty || cell.annotations.length > 0)?.key ?? null;

  useEffect(() => {
    document.documentElement.dataset.renderedDoc = resolved.docId;
    const root = gridRef.current;
    if (!root || !firstContentKey) return undefined;
    const firstCell = root.querySelector<HTMLElement>(`[data-cell-key="${firstContentKey}"]`);
    const glyph = firstCell?.querySelector<HTMLImageElement>('img.dot-glyph-primary') ?? null;
    let settled = false;
    const markReadable = () => {
      if (settled) return;
      settled = true;
      const ms = performance.now();
      window.__firstReadableMs = ms;
      document.documentElement.dataset.firstReadable = resolved.docId;
      void controller.markFirstReadable(ms);
    };
    const scheduleMark = () => {
      requestAnimationFrame(() => requestAnimationFrame(markReadable));
    };
    if (!glyph || (glyph.complete && glyph.naturalWidth > 0)) {
      scheduleMark();
    } else {
      glyph.addEventListener('load', scheduleMark, { once: true });
      glyph.addEventListener('error', scheduleMark, { once: true });
      const fallback = window.setTimeout(scheduleMark, 1500);
      return () => {
        window.clearTimeout(fallback);
        glyph.removeEventListener('load', scheduleMark);
        glyph.removeEventListener('error', scheduleMark);
      };
    }
    return undefined;
  }, [resolved.docId, firstContentKey, resolved.cells]);

  return (
    <div className="grid-scroll" ref={gridRef} data-grid-scroll="1" data-rows={resolved.rows} data-cols={resolved.cols}>
      <div
        className="braille-grid"
        data-braille-grid="1"
        data-doc-id={resolved.docId}
        style={{ ['--grid-cols' as string]: String(resolved.cols) }}
        role="grid"
        aria-label={`${resolved.docId} 点阵表格，${resolved.rows} 行 ${resolved.cols} 列`}
      >
        {resolved.cells.map((cell) => (
          <CellView
            key={cell.key}
            cell={cell}
            dotById={dotById}
            selected={selectedKey === cell.key}
            firstContent={cell.key === firstContentKey}
            onSelect={onSelect}
          />
        ))}
      </div>
    </div>
  );
}
