import { memo, useMemo } from 'react';
import type { MapData, Placement } from '../core/types';
import type { PatternCache } from '../core/patternCache';
import { Glyph } from './Glyph';

interface CanvasProps {
  data: MapData;
  placements: Placement[];
  activeLayerId: string;
  cache: PatternCache;
  svgRef: React.RefObject<SVGSVGElement>;
}

function pointsAttribute(points: { x: number; y: number }[]): string {
  return points.map((point) => `${point.x},${point.y}`).join(' ');
}

export const Canvas = memo(function Canvas({
  data,
  placements,
  activeLayerId,
  cache,
  svgRef,
}: CanvasProps) {
  const symbolsById = useMemo(() => {
    const map = new Map(data.symbols.map((symbol) => [symbol.id, symbol]));
    return map;
  }, [data.symbols]);

  return (
    <div className="canvas-wrap" data-testid="canvas-wrap">
      <svg
        ref={svgRef}
        className={`canvas-svg ${activeLayerId ? '' : 'booting'}`}
        data-testid="canvas"
        viewBox={`0 0 ${data.canvas.width} ${data.canvas.height}`}
        preserveAspectRatio="xMidYMid meet"
        role="application"
        aria-label="触觉地图画布"
      >
        {data.layers.map((layer) => (
          <g
            key={layer.id}
            data-testid={`layer-group-${layer.id}`}
            style={{ visibility: layer.id === activeLayerId ? 'visible' : 'hidden' }}
          >
            <g className="regions-layer">
              {data.regions
                .filter((region) => region.layerId === layer.id)
                .map((region) => (
                  <polygon
                    key={region.id}
                    className="region-polygon"
                    points={pointsAttribute(region.polygon)}
                    data-region-id={region.id}
                  />
                ))}
            </g>
            <g className="placements-layer">
              {placements
                .filter((placement) => placement.layerId === layer.id)
                .map((placement) => {
                  const symbol = symbolsById.get(placement.symbolId);
                  return (
                    <g
                      key={placement.id}
                      className="placement-node"
                      data-testid={`placement-${placement.id}`}
                      data-placement-id={placement.id}
                      transform={`translate(${placement.x} ${placement.y})`}
                    >
                      <circle r={14} fill="#ffffff" fillOpacity={0.0001} stroke="none" />
                      <foreignObject x={-13} y={-13} width={26} height={26} pointerEvents="none">
                        <Glyph
                          cache={cache}
                          symbolId={placement.symbolId}
                          patternFile={symbol?.patternFile ?? null}
                          regionId={placement.regionId}
                          size={26}
                        />
                      </foreignObject>
                      <text className="glyph-label" x={0} y={22} textAnchor="middle" pointerEvents="none">
                        {placement.id.slice(1)}
                      </text>
                    </g>
                  );
                })}
            </g>
          </g>
        ))}
      </svg>
    </div>
  );
});
