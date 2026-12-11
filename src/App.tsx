import { useCallback, useEffect, useMemo, useRef, useState, useSyncExternalStore } from 'react';
import { Canvas } from './components/Canvas';
import { History } from './components/History';
import { Panel } from './components/Panel';
import { InputBus } from './core/bus';
import { clientToWorld } from './core/geometry';
import { PatternCache } from './core/patternCache';
import type { WorkbenchStore, ViewStore } from './core/store';
import type { EditCommand, MapData, Placement, PrebootCommand } from './core/types';

interface AppProps {
  data: MapData;
  store: WorkbenchStore;
  view: ViewStore;
  bus: InputBus;
  cache: PatternCache;
}


export function App({ data, store, view, bus, cache }: AppProps) {
  const svgRef = useRef<SVGSVGElement>(null);
  const [editable, setEditable] = useState(false);
  const wiredRef = useRef(false);

  const state = useSyncExternalStore(
    (listener) => store.subscribe(listener),
    () => store.state,
  );
  const activeLayerId = useSyncExternalStore(
    (listener) => view.subscribe(listener),
    () => view.layerId,
  );

  const placements: Placement[] = useMemo(() => Object.values(state.placements), [state]);
  const regionBySymbol = useMemo(() => {
    const map = new Map<string, string>();
    for (const placement of placements) map.set(placement.symbolId, placement.regionId);
    return map;
  }, [placements]);

  const worldAt = useCallback(
    (clientX: number, clientY: number) => {
      const svg = svgRef.current;
      const rect = svg?.getBoundingClientRect();
      if (!rect) return { x: 0, y: 0 };
      return clientToWorld(
        clientX,
        clientY,
        rect,
        data.canvas.width,
        data.canvas.height,
        data.canvas.grid,
      );
    },
    [data.canvas],
  );

  const switchLayer = useCallback(
    (layerId: string) => {
      performance.mark(`switch-start-${layerId}`);
      view.setLayer(layerId);
      requestAnimationFrame(() =>
        requestAnimationFrame(() => {
          performance.mark(`switch-visible-${layerId}`);
          try {
            performance.measure(
              `switch-${layerId}`,
              `switch-start-${layerId}`,
              `switch-visible-${layerId}`,
            );
          } catch {
            /* measure already recorded */
          }
        }),
      );
    },
    [view],
  );

  const dispatch = useCallback((command: EditCommand) => bus.enqueue(command), [bus]);

  const movePlacementToLayer = useCallback(
    (placementId: string, layerId: string) => {
      bus.enqueue({
        type: 'moveLayer',
        gestureId: `api-g-${Date.now()}-${Math.random().toString(36).slice(2, 8)}`,
        placementId,
        at: Date.now(),
        layerId,
      });
    },
    [bus],
  );

  useEffect(() => {
    bus.setDeps({
      clientToWorld: worldAt,
      store,
      now: () => Date.now(),
    });
  }, [bus, store, worldAt]);

  useEffect(() => {
    const svg = svgRef.current;
    if (!svg) return;
    const resolveTarget = (clientX: number, clientY: number): string | null => {
      const element = document.elementFromPoint(clientX, clientY);
      const node = element?.closest('[data-placement-id]') as HTMLElement | null;
      return node?.dataset.placementId ?? null;
    };
    const handleDown = (event: PointerEvent) => {
      const placementId = resolveTarget(event.clientX, event.clientY);
      if (!placementId) return;
      event.preventDefault();
      bus.begin(event.pointerId, placementId, event.clientX, event.clientY);
      (event.target as Element).setPointerCapture?.(event.pointerId);
    };
    const handleMove = (event: PointerEvent) => {
      bus.move(event.pointerId, event.clientX, event.clientY);
    };
    const handleUp = (event: PointerEvent) => {
      bus.end(event.pointerId);
    };
    const handleCancel = (event: PointerEvent) => {
      bus.cancel(event.pointerId);
    };
    svg.addEventListener('pointerdown', handleDown);
    svg.addEventListener('pointermove', handleMove);
    svg.addEventListener('pointerup', handleUp);
    svg.addEventListener('pointercancel', handleCancel);
    return () => {
      svg.removeEventListener('pointerdown', handleDown);
      svg.removeEventListener('pointermove', handleMove);
      svg.removeEventListener('pointerup', handleUp);
      svg.removeEventListener('pointercancel', handleCancel);
    };
  }, [bus]);

  useEffect(() => {
    if (wiredRef.current) return;
    wiredRef.current = true;
    for (const item of (window.__preboot ?? []) as PrebootCommand[]) {
      if ('__type' in item && item.__type === 'switchLayer') {
        view.setLayer(item.layerId);
      } else if ('type' in item) {
        bus.enqueue(item);
      }
    }
    const flushed = bus.ready();
    window.__prebootReady = true;
    window.__tactileMap = {
      dispatch,
      switchLayer,
      movePlacementToLayer,
      editable: true,
      queuedCount: () => bus.queuedCount,
      flushedCount: () => flushed.length,
      getState: () => store.state,
      view,
      store,
    };
    setEditable(true);
    performance.mark('app-editable');
    try {
      performance.measure('nav-to-editable', 'navigationStart', 'app-editable');
    } catch {
      /* legacy timing unavailable */
    }
  }, [bus, dispatch, movePlacementToLayer, store, switchLayer, view]);

  return (
    <div className="app" data-testid="app" data-editable={editable ? 'true' : 'false'}>
      <header className="header" data-testid="header">
        <div className="brand">
          <h1>触觉地图设计工作台</h1>
          <span className={`status-pill ${editable ? 'ready' : ''}`} data-testid="status-pill">
            {editable ? '可编辑' : '资料加载中'}
          </span>
        </div>
        <div className="layer-controls" data-testid="layer-controls">
          <div className="layer-indicator" data-testid="layer-indicator">
            当前图层：{data.layers.find((layer) => layer.id === activeLayerId)?.name ?? activeLayerId}
          </div>
          <div className="layer-tabs">
            {data.layers.map((layer) => (
              <button
                key={layer.id}
                type="button"
                className={`layer-tab ${layer.id === activeLayerId ? 'active' : ''}`}
                data-testid={`layer-tab-${layer.id}`}
                onClick={() => switchLayer(layer.id)}
              >
                {layer.name}
              </button>
            ))}
          </div>
          <div className="preview-strip" data-testid="preview-strip">
            {data.layers.map((layer) => (
              <button
                key={layer.id}
                type="button"
                className={`preview-card ${layer.id === activeLayerId ? 'active' : ''}`}
                data-testid={`preview-card-${layer.id}`}
                onClick={() => switchLayer(layer.id)}
                aria-label={`预览 ${layer.name}`}
              >
                <svg viewBox={`0 0 ${data.canvas.width} ${data.canvas.height}`}>
                  {data.regions
                    .filter((region) => region.layerId === layer.id)
                    .map((region) => (
                      <polygon
                        key={region.id}
                        points={region.polygon.map((point) => `${point.x},${point.y}`).join(' ')}
                        fill="rgba(29,78,216,0.12)"
                        stroke="#7b8794"
                        strokeWidth={12}
                      />
                    ))}
                </svg>
                <span>{layer.name}</span>
              </button>
            ))}
          </div>
        </div>
      </header>
      <Canvas
        data={data}
        placements={placements}
        activeLayerId={activeLayerId}
        cache={cache}
        svgRef={svgRef}
      />
      <Panel symbols={data.symbols} cache={cache} regionBySymbol={regionBySymbol} />
      <History entries={state.history} />
    </div>
  );
}
