import { memo } from 'react';
import type { SymbolDef } from '../core/types';
import type { PatternCache } from '../core/patternCache';
import { Glyph } from './Glyph';

interface PanelProps {
  symbols: SymbolDef[];
  cache: PatternCache;
  regionBySymbol: Map<string, string>;
}

export const Panel = memo(function Panel({ symbols, cache, regionBySymbol }: PanelProps) {
  return (
    <aside className="panel" data-testid="symbol-panel">
      <h2>触觉符号面板（{symbols.length}）</h2>
      <div className="panel-list" data-testid="panel-list">
        {symbols.map((symbol) => (
          <div className="panel-item" key={symbol.id} data-testid={`panel-item-${symbol.id}`}>
            <Glyph
              cache={cache}
              symbolId={symbol.id}
              patternFile={symbol.patternFile}
              regionId={regionBySymbol.get(symbol.id) ?? '-'}
              size={34}
            />
            <span className="meta">
              <strong>{symbol.id}</strong>
              <span>{symbol.category}</span>
              <span>{symbol.patternFile ? '含图样' : '无图样'}</span>
            </span>
          </div>
        ))}
      </div>
    </aside>
  );
});
