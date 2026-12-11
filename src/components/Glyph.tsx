import { useEffect, useState } from 'react';
import type { PatternCache, PatternState } from '../core/patternCache';

interface GlyphProps {
  cache: PatternCache;
  symbolId: string;
  patternFile: string | null;
  regionId: string;
  size?: number;
}

export function Glyph({ cache, symbolId, patternFile, regionId, size = 30 }: GlyphProps) {
  const [state, setState] = useState<PatternState>(() => cache.resolve(symbolId, patternFile));

  useEffect(() => {
    setState(cache.resolve(symbolId, patternFile));
    if (!patternFile) return;
    let active = true;
    const unsubscribe = cache.subscribe(symbolId, patternFile, (next) => {
      if (active) setState(next);
    });
    return () => {
      active = false;
      unsubscribe();
    };
  }, [cache, symbolId, patternFile]);

  if (state.status === 'ready') {
    return (
      <span
        className="glyph-box"
        style={{ width: size, height: size }}
        data-testid={`glyph-ready-${symbolId}`}
        dangerouslySetInnerHTML={{ __html: state.svg }}
      />
    );
  }

  if (state.status === 'missing') {
    return (
      <span
        className="glyph-box glyph-missing"
        style={{ width: size, height: size }}
        data-testid={`glyph-missing-${symbolId}`}
        title={`无图样 · 区域 ${regionId} · 符号 ${symbolId}`}
      >
        {regionId}/{symbolId}
      </span>
    );
  }

  if (state.status === 'error') {
    return (
      <span
        className="glyph-box glyph-error"
        style={{ width: size, height: size }}
        data-testid={`glyph-error-${symbolId}`}
      >
        图样错误
      </span>
    );
  }

  return (
    <span
      className="glyph-box"
      style={{ width: size, height: size }}
      data-testid={`glyph-pending-${symbolId}`}
    >
      <span className="glyph-pending" />
    </span>
  );
}
