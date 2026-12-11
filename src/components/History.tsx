import { memo } from 'react';
import type { HistoryEntry } from '../core/types';

interface HistoryProps {
  entries: HistoryEntry[];
}

export const History = memo(function History({ entries }: HistoryProps) {
  return (
    <section className="history" data-testid="history-panel">
      <div className="history-head">
        <h2>编辑记录（{entries.length}）</h2>
        <span data-testid="history-count">{entries.length}</span>
      </div>
      <div className="history-list" data-testid="history-list">
        {entries
          .slice()
          .reverse()
          .map((entry) => (
            <div
              className="history-row"
              key={entry.gestureId}
              data-testid={`history-row-${entry.gestureId}`}
              data-gesture-id={entry.gestureId}
            >
              {entry.type === 'drag'
                ? `拖动 ${entry.placementId}: (${entry.fromX},${entry.fromY}) → (${entry.toX},${entry.toY})`
                : `改层 ${entry.placementId}: ${entry.fromLayer} → ${entry.toLayer}`}
            </div>
          ))}
      </div>
    </section>
  );
});
