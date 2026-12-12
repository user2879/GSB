import type {
  CommunityHull,
  GraphEdge,
  GraphNode,
  RenderGroup,
  RenderStats,
  ScreenPoint,
  Viewport,
  WorldPoint
} from './types';
import { clamp, communityColor, convexHull } from './utils';

type EdgeBucket = {
  key: string;
  cross: boolean;
  bucket: number;
  edges: GraphEdge[];
};

const EDGE_BUCKET_COUNT = 4;
const NODE_ACCENT = '#c85931';
const NODE_INK = '#173b35';

export class GraphRenderer {
  readonly canvas: HTMLCanvasElement;
  private readonly host: HTMLElement;
  private readonly ctx: CanvasRenderingContext2D;
  private readonly resizeObserver: ResizeObserver;
  private width = 0;
  private height = 0;
  private dpr = 1;
  private visibleNodes: GraphNode[] = [];
  private visibleEdges: GraphEdge[] = [];
  private nodeMap = new Map<string, GraphNode>();
  private groups: RenderGroup[] = [];
  private groupsByNode = new Map<string, RenderGroup>();
  private hulls: CommunityHull[] = [];
  private edgeBuckets: EdgeBucket[] = [];
  private viewport: Viewport = { scale: 1, x: 0, y: 0 };
  private pendingFrame = false;
  private rafId = 0;
  private selectedNodeIds = new Set<string>();
  private hoveredNodeIds = new Set<string>();
  private selectedEdgeId: string | null = null;
  private focusedCommunity: string | null = null;
  private lastFrameStart = 0;
  private frameIntervals: number[] = [];
  private lastDrawMs = 0;
  private renderCount = 0;
  private liveUntil = 0;
  private samplingFrames = false;
  private edgeCache: HTMLCanvasElement | null = null;
  private edgeCacheCtx: CanvasRenderingContext2D | null = null;
  private edgeCacheDirty = true;
  private nodeCache: HTMLCanvasElement | null = null;
  private nodeCacheCtx: CanvasRenderingContext2D | null = null;
  private nodeCacheDirty = true;
  private sceneCache: HTMLCanvasElement | null = null;
  private sceneCacheCtx: CanvasRenderingContext2D | null = null;
  private sceneCacheViewport: Viewport | null = null;
  private sceneCacheDirty = true;
  private dragExcludedNodeIds = new Set<string>();
  private dragIncidentEdges: GraphEdge[] = [];
  private dragExcludedCommunities = new Set<string>();
  private stackGroups: RenderGroup[] = [];
  private groupsByCommunity = new Map<string, RenderGroup[]>();
  private onStats?: (stats: RenderStats, renderer: GraphRenderer) => void;
  private destroyed = false;
  private hasViewport = false;

  constructor(host: HTMLElement, canvas: HTMLCanvasElement, onStats?: (stats: RenderStats, renderer: GraphRenderer) => void) {
    const context = canvas.getContext('2d', { alpha: true, desynchronized: true });
    if (!context) throw new Error('Canvas 2D is not available');
    this.host = host;
    this.canvas = canvas;
    this.ctx = context;
    this.onStats = onStats;
    this.resizeObserver = new ResizeObserver(() => this.resize());
    this.resizeObserver.observe(host);
    this.resize();
  }

  destroy(): void {
    this.destroyed = true;
    this.resizeObserver.disconnect();
    if (this.rafId) cancelAnimationFrame(this.rafId);
  }

  get isPending(): boolean {
    return this.pendingFrame;
  }

  get isLive(): boolean {
    return performance.now() < this.liveUntil;
  }

  get metrics() {
    return {
      renders: this.renderCount,
      pendingFrames: this.pendingFrame ? 1 : 0,
      lastFrameMs: this.lastDrawMs,
      frameIntervals: this.frameIntervals.slice()
    };
  }

  resetFrameMetrics(): void {
    this.frameIntervals = [];
    this.lastFrameStart = 0;
    this.samplingFrames = true;
  }

  pauseFrameSampling(): void {
    this.samplingFrames = false;
    this.lastFrameStart = 0;
  }

  keepAlive(durationMs = 240): void {
    this.liveUntil = Math.max(this.liveUntil, performance.now() + durationMs);
    this.schedule();
  }

  commitEdgeCache(): void {
    const cached = this.sceneCacheViewport;
    const current = this.viewport;
    if (
      cached &&
      !this.edgeCacheDirty &&
      !this.nodeCacheDirty &&
      !this.sceneCacheDirty &&
      cached.scale === current.scale &&
      cached.x === current.x &&
      cached.y === current.y
    ) {
      return;
    }
    this.edgeCacheDirty = true;
    this.nodeCacheDirty = true;
    this.sceneCacheDirty = true;
    this.sceneCacheDirty = true;
    this.schedule();
  }

  setDragExclusion(nodeIds: string[]): void {
    this.dragExcludedNodeIds = new Set(nodeIds);
    this.dragExcludedCommunities.clear();
    for (const id of nodeIds) {
      const node = this.nodeMap.get(id);
      if (node) this.dragExcludedCommunities.add(node.community);
    }
    this.dragIncidentEdges = this.visibleEdges.filter(
      (edge) => this.dragExcludedNodeIds.has(edge.source) || this.dragExcludedNodeIds.has(edge.target)
    );
    this.edgeCacheDirty = true;
    this.nodeCacheDirty = true;
    this.sceneCacheDirty = true;
    this.schedule();
  }

  endDragExclusion(): void {
    if (this.dragExcludedNodeIds.size === 0) return;
    this.dragExcludedNodeIds.clear();
    this.dragIncidentEdges = [];
    this.dragExcludedCommunities.clear();
    this.edgeCacheDirty = true;
    this.nodeCacheDirty = true;
    this.sceneCacheDirty = true;
    this.schedule();
  }

  get size(): ScreenPoint {
    return { x: this.width, y: this.height };
  }

  getViewport(): Viewport {
    return { ...this.viewport };
  }

  setViewport(viewport: Viewport): void {
    this.viewport = viewport;
    this.hasViewport = true;
    this.schedule();
  }

  setSelection(nodeIds: string[], edgeId: string | null): void {
    this.selectedNodeIds = new Set(nodeIds);
    this.selectedEdgeId = edgeId;
    this.schedule();
  }

  setHover(nodeIds: string[]): void {
    const previous = this.hoveredNodeIds;
    this.hoveredNodeIds = new Set(nodeIds);
    if (previous.size !== this.hoveredNodeIds.size || [...previous].some((id) => !this.hoveredNodeIds.has(id))) {
      this.schedule();
    }
  }

  setFocus(community: string | null): void {
    if (this.focusedCommunity === community) return;
    this.focusedCommunity = community;
    this.nodeCacheDirty = true;
    this.sceneCacheDirty = true;
    this.schedule();
  }

  setVisible(nodes: GraphNode[], edges: GraphEdge[], fit = false): void {
    this.visibleNodes = nodes;
    this.visibleEdges = edges;
    this.nodeMap = new Map(nodes.map((node) => [node.id, node]));
    this.rebuildGroups();
    this.rebuildEdgeBuckets();
    this.edgeCacheDirty = true;
    this.nodeCacheDirty = true;
    this.sceneCacheDirty = true;
    if (fit) this.fitVisible();
    this.schedule();
  }

  refreshPositions(preserveEdgeCache = false): void {
    this.rebuildGroups();
    this.rebuildEdgeBuckets(true);
    if (!preserveEdgeCache) {
      this.edgeCacheDirty = true;
      this.nodeCacheDirty = true;
      this.sceneCacheDirty = true;
    }
    this.schedule();
  }

  refreshDraggedPositions(): void {
    if (this.dragExcludedNodeIds.size === 0) {
      this.refreshPositions(true);
      return;
    }
    for (const id of this.dragExcludedNodeIds) {
      const node = this.nodeMap.get(id);
      const group = this.groupsByNode.get(id);
      if (!node || !group) continue;
      group.x = node.x;
      group.y = node.y;
    }
    for (const community of this.dragExcludedCommunities) {
      const groups = this.groupsByCommunity.get(community) || [];
      if (groups.length === 0) continue;
      const points = groups.map((group) => ({ x: group.x, y: group.y }));
      const count = groups.reduce((sum, group) => sum + group.nodes.length, 0);
      const hull: CommunityHull = {
        community,
        label: groups[0]?.nodes[0]?.communityLabel || '',
        color: communityColor(community),
        points: convexHull(points),
        count
      };
      const index = this.hulls.findIndex((candidate) => candidate.community === community);
      if (index >= 0) this.hulls[index] = hull;
      else this.hulls.push(hull);
    }
    this.schedule();
  }

  fitVisible(padding = 74): void {
    this.fitNodes(this.visibleNodes, padding);
  }

  fitNodes(nodes: GraphNode[], padding = 74): void {
    if (this.width === 0 || this.height === 0) return;
    if (nodes.length === 0) {
      this.viewport = { scale: 1, x: this.width / 2, y: this.height / 2 };
      this.hasViewport = true;
      this.schedule();
      return;
    }
    let minX = Infinity;
    let minY = Infinity;
    let maxX = -Infinity;
    let maxY = -Infinity;
    for (const node of nodes) {
      if (node.x < minX) minX = node.x;
      if (node.x > maxX) maxX = node.x;
      if (node.y < minY) minY = node.y;
      if (node.y > maxY) maxY = node.y;
    }
    const worldWidth = Math.max(maxX - minX, 24);
    const worldHeight = Math.max(maxY - minY, 24);
    const availableWidth = Math.max(80, this.width - padding * 2);
    const availableHeight = Math.max(80, this.height - padding * 2);
    const scale = clamp(Math.min(availableWidth / worldWidth, availableHeight / worldHeight), 0.035, 7);
    const centerX = (minX + maxX) / 2;
    const centerY = (minY + maxY) / 2;
    this.viewport = {
      scale,
      x: this.width / 2 - centerX * scale,
      y: this.height / 2 - centerY * scale
    };
    this.hasViewport = true;
    this.schedule();
  }

  fitCommunity(community: string, padding = 88): void {
    const nodes = this.visibleNodes.filter((node) => node.community === community);
    this.fitNodes(nodes, padding);
  }

  zoomBy(factor: number): void {
    this.zoomAt(this.width / 2, this.height / 2, factor);
  }

  zoomAt(screenX: number, screenY: number, factor: number): void {
    const previous = this.viewport;
    const worldX = (screenX - previous.x) / previous.scale;
    const worldY = (screenY - previous.y) / previous.scale;
    const scale = clamp(previous.scale * factor, 0.025, 18);
    this.viewport = {
      scale,
      x: screenX - worldX * scale,
      y: screenY - worldY * scale
    };
    this.hasViewport = true;
    this.schedule();
  }

  setTransform(scale: number, x: number, y: number): void {
    this.viewport = { scale: clamp(scale, 0.025, 18), x, y };
    this.hasViewport = true;
    this.schedule();
  }

  panBy(dx: number, dy: number): void {
    this.viewport = { ...this.viewport, x: this.viewport.x + dx, y: this.viewport.y + dy };
    this.hasViewport = true;
    this.schedule();
  }

  worldToScreen(x: number, y: number): ScreenPoint {
    return {
      x: x * this.viewport.scale + this.viewport.x,
      y: y * this.viewport.scale + this.viewport.y
    };
  }

  screenToWorld(x: number, y: number): WorldPoint {
    return {
      x: (x - this.viewport.x) / this.viewport.scale,
      y: (y - this.viewport.y) / this.viewport.scale
    };
  }

  hitTestNode(screenX: number, screenY: number): RenderGroup | null {
    let nearest: RenderGroup | null = null;
    let nearestDistance = Infinity;
    for (const group of this.groups) {
      const x = group.x * this.viewport.scale + this.viewport.x;
      const y = group.y * this.viewport.scale + this.viewport.y;
      const dx = x - screenX;
      const dy = y - screenY;
      const distance = dx * dx + dy * dy;
      const threshold = group.nodes.length > 1 ? 12 : 9;
      if (distance <= threshold * threshold && distance < nearestDistance) {
        nearest = group;
        nearestDistance = distance;
      }
    }
    return nearest;
  }

  hitTestEdge(screenX: number, screenY: number): GraphEdge | null {
    let nearest: GraphEdge | null = null;
    let nearestDistance = 6.5;
    for (const edge of this.visibleEdges) {
      const source = this.nodeMap.get(edge.source);
      const target = this.nodeMap.get(edge.target);
      if (!source || !target) continue;
      const ax = source.x * this.viewport.scale + this.viewport.x;
      const ay = source.y * this.viewport.scale + this.viewport.y;
      const bx = target.x * this.viewport.scale + this.viewport.x;
      const by = target.y * this.viewport.scale + this.viewport.y;
      const distance = pointToSegmentDistance(screenX, screenY, ax, ay, bx, by);
      if (distance < nearestDistance) {
        nearestDistance = distance;
        nearest = edge;
      }
    }
    return nearest;
  }

  getNode(id: string): GraphNode | undefined {
    return this.nodeMap.get(id);
  }

  getGroupForNode(id: string): RenderGroup | undefined {
    return this.groupsByNode.get(id);
  }

  getVisibleNodes(): GraphNode[] {
    return this.visibleNodes;
  }

  getVisibleEdges(): GraphEdge[] {
    return this.visibleEdges;
  }

  getHulls(): CommunityHull[] {
    return this.hulls;
  }

  schedule(): void {
    if (this.destroyed || this.pendingFrame) return;
    this.pendingFrame = true;
    this.rafId = requestAnimationFrame(() => {
      this.rafId = 0;
      this.pendingFrame = false;
      this.draw();
    });
  }

  renderNow(): void {
    if (this.rafId) cancelAnimationFrame(this.rafId);
    this.rafId = 0;
    this.pendingFrame = false;
    this.draw();
  }

  private resize(): void {
    const rect = this.host.getBoundingClientRect();
    if (rect.width < 1 || rect.height < 1) return;
    const oldWidth = this.width;
    const oldHeight = this.height;
    this.width = rect.width;
    this.height = rect.height;
    this.dpr = Math.min(window.devicePixelRatio || 1, 2);
    const pixelWidth = Math.max(1, Math.round(this.width * this.dpr));
    const pixelHeight = Math.max(1, Math.round(this.height * this.dpr));
    if (this.canvas.width !== pixelWidth || this.canvas.height !== pixelHeight) {
      this.canvas.width = pixelWidth;
      this.canvas.height = pixelHeight;
      this.edgeCacheDirty = true;
      this.nodeCacheDirty = true;
    }
    if (this.hasViewport && oldWidth > 0 && oldHeight > 0) {
      this.viewport.x += (this.width - oldWidth) / 2;
      this.viewport.y += (this.height - oldHeight) / 2;
    }
    this.schedule();
  }

  private rebuildGroups(): void {
    const groups = new Map<string, RenderGroup>();
    for (const node of this.visibleNodes) {
      const key = `${node.x.toFixed(6)}:${node.y.toFixed(6)}`;
      let group = groups.get(key);
      if (!group) {
        group = {
          key,
          x: node.x,
          y: node.y,
          nodes: [],
          ids: [],
          community: node.community,
          color: communityColor(node.community)
        };
        groups.set(key, group);
      }
      group.nodes.push(node);
      group.ids.push(node.id);
    }
    this.groups = [...groups.values()];
    this.stackGroups = this.groups.filter((group) => group.nodes.length > 1);
    this.groupsByNode.clear();
    this.groupsByCommunity.clear();
    for (const group of this.groups) {
      for (const id of group.ids) this.groupsByNode.set(id, group);
      const communityGroups = this.groupsByCommunity.get(group.community) || [];
      communityGroups.push(group);
      this.groupsByCommunity.set(group.community, communityGroups);
    }
    this.rebuildHulls();
  }

  private rebuildHulls(): void {
    const pointsByCommunity = new Map<string, { points: WorldPoint[]; count: number; label: string }>();
    for (const group of this.groups) {
      let entry = pointsByCommunity.get(group.community);
      if (!entry) {
        entry = {
          points: [],
          count: 0,
          label: group.nodes[0]?.communityLabel || ''
        };
        pointsByCommunity.set(group.community, entry);
      }
      entry.points.push({ x: group.x, y: group.y });
      entry.count += group.nodes.length;
    }
    this.hulls = [...pointsByCommunity.entries()]
      .map(([community, entry]) => ({
        community,
        label: entry.label,
        color: communityColor(community),
        points: convexHull(entry.points),
        count: entry.count
      }))
      .sort((a, b) => b.count - a.count);
  }

  private rebuildEdgeBuckets(onlyStrengths = false): void {
    if (onlyStrengths && this.edgeBuckets.length > 0) {
      const allBuckets = new Map<string, EdgeBucket>();
      for (let i = 0; i < EDGE_BUCKET_COUNT; i++) {
        allBuckets.set(`in:${i}`, { key: `in:${i}`, cross: false, bucket: i, edges: [] });
        allBuckets.set(`cross:${i}`, { key: `cross:${i}`, cross: true, bucket: i, edges: [] });
      }
      for (const edge of this.visibleEdges) {
        const source = this.nodeMap.get(edge.source);
        const cross = source ? source.community !== this.nodeMap.get(edge.target)?.community : false;
        const bucket = clamp(Math.floor(edge.strength * EDGE_BUCKET_COUNT), 0, EDGE_BUCKET_COUNT - 1);
        allBuckets.get(`${cross ? 'cross' : 'in'}:${bucket}`)?.edges.push(edge);
      }
      this.edgeBuckets = [...allBuckets.values()];
      return;
    }
    const allBuckets = new Map<string, EdgeBucket>();
    for (let i = 0; i < EDGE_BUCKET_COUNT; i++) {
      allBuckets.set(`in:${i}`, { key: `in:${i}`, cross: false, bucket: i, edges: [] });
      allBuckets.set(`cross:${i}`, { key: `cross:${i}`, cross: true, bucket: i, edges: [] });
    }
    for (const edge of this.visibleEdges) {
      const source = this.nodeMap.get(edge.source);
      const target = this.nodeMap.get(edge.target);
      if (!source || !target) continue;
      const cross = source.community !== target.community;
      const bucket = clamp(Math.floor(edge.strength * EDGE_BUCKET_COUNT), 0, EDGE_BUCKET_COUNT - 1);
      allBuckets.get(`${cross ? 'cross' : 'in'}:${bucket}`)?.edges.push(edge);
    }
    this.edgeBuckets = [...allBuckets.values()];
  }

  private draw(): void {
    if (this.width < 1 || this.height < 1) return;
    const start = performance.now();
    if (this.samplingFrames && this.lastFrameStart > 0) {
      const interval = start - this.lastFrameStart;
      if (interval > 0 && interval < 300) {
        this.frameIntervals.push(interval);
        if (this.frameIntervals.length > 300) this.frameIntervals.shift();
      }
    }
    this.lastFrameStart = start;
    const ctx = this.ctx;
    ctx.setTransform(this.dpr, 0, 0, this.dpr, 0, 0);
    ctx.clearRect(0, 0, this.width, this.height);
    ctx.lineCap = 'round';
    ctx.lineJoin = 'round';
    this.drawDynamicHulls(ctx);
    this.drawCachedScene(ctx);
    this.drawIncidentEdges(ctx);
    this.drawSelectedEdge(ctx);
    this.drawDynamicNodes(ctx);
    this.drawNodeOverlays(ctx);
    this.drawDynamicCommunityLabels(ctx);
    const end = performance.now();
    this.lastDrawMs = end - start;
    this.renderCount++;
    this.canvas.dataset.renderedNodes = String(this.visibleNodes.length);
    this.canvas.dataset.renderedEdges = String(this.visibleEdges.length);
    this.canvas.dataset.renderedGroups = String(this.groups.length);
    this.canvas.dataset.drawMs = this.lastDrawMs.toFixed(2);
    if (!this.destroyed && this.liveUntil > end) this.schedule();
    this.onStats?.(
      {
        nodes: this.visibleNodes.length,
        edges: this.visibleEdges.length,
        groups: this.groups.length,
        drawMs: this.lastDrawMs,
        viewport: { ...this.viewport }
      },
      this
    );
  }

  private drawDynamicHulls(ctx: CanvasRenderingContext2D): void {
    if (this.dragExcludedCommunities.size === 0) return;
    this.drawHullsFor(ctx, this.hulls.filter((hull) => this.dragExcludedCommunities.has(hull.community)));
  }

  private drawHullsFor(ctx: CanvasRenderingContext2D, hulls: CommunityHull[]): void {
    for (const hull of hulls) {
      const focused = this.focusedCommunity === null || this.focusedCommunity === hull.community;
      const points = hull.points.map((point) => this.worldToScreen(point.x, point.y));
      if (points.length === 0) continue;
      const expanded = expandPoints(points, hull.count <= 2 ? 20 : 11);
      ctx.save();
      ctx.beginPath();
      if (expanded.length < 3) {
        const center = centroid(expanded);
        const radius = Math.max(20, spreadRadius(expanded) + 14);
        ctx.arc(center.x, center.y, radius, 0, Math.PI * 2);
      } else {
        smoothPolygonPath(ctx, expanded);
      }
      ctx.fillStyle = hexToRgba(hull.color, focused ? 0.075 : 0.024);
      ctx.strokeStyle = hexToRgba(hull.color, focused ? 0.38 : 0.11);
      ctx.lineWidth = this.focusedCommunity === hull.community ? 1.8 : 1.1;
      ctx.setLineDash(this.focusedCommunity === hull.community ? [] : [4, 5]);
      ctx.fill();
      ctx.stroke();
      ctx.restore();
    }
  }

  private ensureEdgeCache(): CanvasRenderingContext2D {
    if (!this.edgeCache) {
      this.edgeCache = document.createElement('canvas');
      this.edgeCacheCtx = this.edgeCache.getContext('2d', { alpha: true });
    }
    const pixelWidth = Math.max(1, Math.round(this.width * this.dpr));
    const pixelHeight = Math.max(1, Math.round(this.height * this.dpr));
    if (this.edgeCache.width !== pixelWidth || this.edgeCache.height !== pixelHeight) {
      this.edgeCache.width = pixelWidth;
      this.edgeCache.height = pixelHeight;
      this.edgeCacheCtx = this.edgeCache.getContext('2d', { alpha: true });
    }
    if (!this.edgeCacheCtx) throw new Error('Unable to create edge cache');
    return this.edgeCacheCtx;
  }

  private rebuildEdgeCache(): void {
    const ctx = this.ensureEdgeCache();
    ctx.setTransform(this.dpr, 0, 0, this.dpr, 0, 0);
    ctx.clearRect(0, 0, this.width, this.height);
    ctx.lineCap = 'round';
    ctx.lineJoin = 'round';
    this.drawEdgeBuckets(ctx, this.dragExcludedNodeIds);
    this.edgeCacheDirty = false;
  }

  private drawEdgeBuckets(ctx: CanvasRenderingContext2D, excluded: Set<string> = new Set()): void {
    const zoomBoost = clamp(Math.log2(this.viewport.scale + 1) * 0.28, 0, 0.6);
    for (const bucket of this.edgeBuckets) {
      if (bucket.edges.length === 0) continue;
      ctx.beginPath();
      let hasLine = false;
      for (const edge of bucket.edges) {
        if (excluded.has(edge.source) || excluded.has(edge.target)) continue;
        const source = this.nodeMap.get(edge.source);
        const target = this.nodeMap.get(edge.target);
        if (!source || !target) continue;
        const ax = source.x * this.viewport.scale + this.viewport.x;
        const ay = source.y * this.viewport.scale + this.viewport.y;
        const bx = target.x * this.viewport.scale + this.viewport.x;
        const by = target.y * this.viewport.scale + this.viewport.y;
        if (!Number.isFinite(ax + ay + bx + by)) continue;
        ctx.moveTo(ax, ay);
        ctx.lineTo(bx, by);
        hasLine = true;
      }
      if (!hasLine) continue;
      if (bucket.cross) {
        ctx.strokeStyle = `rgba(151, 91, 58, ${0.105 + bucket.bucket * 0.034 + zoomBoost * 0.04})`;
        ctx.lineWidth = 0.62 + bucket.bucket * 0.16;
      } else {
        ctx.strokeStyle = `rgba(57, 87, 80, ${0.075 + bucket.bucket * 0.038 + zoomBoost * 0.045})`;
        ctx.lineWidth = 0.48 + bucket.bucket * 0.15;
      }
      ctx.stroke();
    }
  }

  private ensureSceneCache(): CanvasRenderingContext2D {
    if (!this.sceneCache) {
      this.sceneCache = document.createElement('canvas');
      this.sceneCacheCtx = this.sceneCache.getContext('2d', { alpha: true });
    }
    const pixelWidth = Math.max(1, Math.round(this.width * this.dpr));
    const pixelHeight = Math.max(1, Math.round(this.height * this.dpr));
    if (this.sceneCache.width !== pixelWidth || this.sceneCache.height !== pixelHeight) {
      this.sceneCache.width = pixelWidth;
      this.sceneCache.height = pixelHeight;
      this.sceneCacheCtx = this.sceneCache.getContext('2d', { alpha: true });
    }
    if (!this.sceneCacheCtx) throw new Error('Unable to create scene cache');
    return this.sceneCacheCtx;
  }

  private rebuildSceneCache(): void {
    if (this.edgeCacheDirty) this.rebuildEdgeCache();
    if (this.nodeCacheDirty) this.rebuildNodeCache();
    const ctx = this.ensureSceneCache();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.setTransform(this.dpr, 0, 0, this.dpr, 0, 0);
    ctx.clearRect(0, 0, this.width, this.height);
    const staticHulls = this.dragExcludedCommunities.size
      ? this.hulls.filter((hull) => !this.dragExcludedCommunities.has(hull.community))
      : this.hulls;
    this.drawHullsFor(ctx, staticHulls);
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    if (this.edgeCache) ctx.drawImage(this.edgeCache, 0, 0);
    if (this.nodeCache) ctx.drawImage(this.nodeCache, 0, 0);
    ctx.setTransform(this.dpr, 0, 0, this.dpr, 0, 0);
    this.drawCommunityLabelsFor(ctx, staticHulls);
    this.sceneCacheViewport = { ...this.viewport };
    this.sceneCacheDirty = false;
  }

  private drawCachedScene(ctx: CanvasRenderingContext2D): void {
    if (!this.sceneCache || !this.sceneCacheViewport || this.sceneCacheDirty || this.edgeCacheDirty || this.nodeCacheDirty) {
      this.rebuildSceneCache();
    }
    if (!this.sceneCache || !this.sceneCacheViewport) return;
    const ratio = this.viewport.scale / this.sceneCacheViewport.scale;
    const destinationX = this.viewport.x - this.sceneCacheViewport.x * ratio;
    const destinationY = this.viewport.y - this.sceneCacheViewport.y * ratio;
    ctx.save();
    ctx.imageSmoothingEnabled = true;
    ctx.drawImage(
      this.sceneCache,
      0,
      0,
      this.sceneCache.width,
      this.sceneCache.height,
      destinationX,
      destinationY,
      this.width * ratio,
      this.height * ratio
    );
    ctx.restore();
  }

  private drawIncidentEdges(ctx: CanvasRenderingContext2D): void {
    if (this.dragExcludedNodeIds.size === 0 || this.dragIncidentEdges.length === 0) return;
    const zoomBoost = clamp(Math.log2(this.viewport.scale + 1) * 0.28, 0, 0.6);
    for (const edge of this.dragIncidentEdges) {
      const source = this.nodeMap.get(edge.source);
      const target = this.nodeMap.get(edge.target);
      if (!source || !target) continue;
      const bucket = clamp(Math.floor(edge.strength * EDGE_BUCKET_COUNT), 0, EDGE_BUCKET_COUNT - 1);
      const cross = source.community !== target.community;
      const ax = source.x * this.viewport.scale + this.viewport.x;
      const ay = source.y * this.viewport.scale + this.viewport.y;
      const bx = target.x * this.viewport.scale + this.viewport.x;
      const by = target.y * this.viewport.scale + this.viewport.y;
      ctx.beginPath();
      ctx.moveTo(ax, ay);
      ctx.lineTo(bx, by);
      ctx.strokeStyle = cross
        ? `rgba(151, 91, 58, ${0.105 + bucket * 0.034 + zoomBoost * 0.04})`
        : `rgba(57, 87, 80, ${0.075 + bucket * 0.038 + zoomBoost * 0.045})`;
      ctx.lineWidth = cross ? 0.62 + bucket * 0.16 : 0.48 + bucket * 0.15;
      ctx.stroke();
    }
  }

  private drawSelectedEdge(ctx: CanvasRenderingContext2D): void {
    if (!this.selectedEdgeId) return;
    const edge = this.visibleEdges.find((candidate) => candidate.id === this.selectedEdgeId);
    const source = edge ? this.nodeMap.get(edge.source) : undefined;
    const target = edge ? this.nodeMap.get(edge.target) : undefined;
    if (!edge || !source || !target) return;
    const ax = source.x * this.viewport.scale + this.viewport.x;
    const ay = source.y * this.viewport.scale + this.viewport.y;
    const bx = target.x * this.viewport.scale + this.viewport.x;
    const by = target.y * this.viewport.scale + this.viewport.y;
    ctx.save();
    ctx.beginPath();
    ctx.moveTo(ax, ay);
    ctx.lineTo(bx, by);
    ctx.strokeStyle = 'rgba(255,255,255,0.95)';
    ctx.lineWidth = 4.6;
    ctx.stroke();
    ctx.beginPath();
    ctx.moveTo(ax, ay);
    ctx.lineTo(bx, by);
    ctx.strokeStyle = NODE_ACCENT;
    ctx.lineWidth = 2.15;
    ctx.stroke();
    ctx.beginPath();
    ctx.arc(ax, ay, 3.4, 0, Math.PI * 2);
    ctx.arc(bx, by, 3.4, 0, Math.PI * 2);
    ctx.fillStyle = NODE_ACCENT;
    ctx.fill();
    ctx.restore();
  }

  private ensureNodeCache(): CanvasRenderingContext2D {
    if (!this.nodeCache) {
      this.nodeCache = document.createElement('canvas');
      this.nodeCacheCtx = this.nodeCache.getContext('2d', { alpha: true });
    }
    const pixelWidth = Math.max(1, Math.round(this.width * this.dpr));
    const pixelHeight = Math.max(1, Math.round(this.height * this.dpr));
    if (this.nodeCache.width !== pixelWidth || this.nodeCache.height !== pixelHeight) {
      this.nodeCache.width = pixelWidth;
      this.nodeCache.height = pixelHeight;
      this.nodeCacheCtx = this.nodeCache.getContext('2d', { alpha: true });
    }
    if (!this.nodeCacheCtx) throw new Error('Unable to create node cache');
    return this.nodeCacheCtx;
  }

  private rebuildNodeCache(): void {
    const ctx = this.ensureNodeCache();
    ctx.setTransform(this.dpr, 0, 0, this.dpr, 0, 0);
    ctx.clearRect(0, 0, this.width, this.height);
    const groups = this.dragExcludedNodeIds.size
      ? this.groups.filter((group) => !group.ids.some((id) => this.dragExcludedNodeIds.has(id)))
      : this.groups;
    this.drawNodeBases(ctx, groups);
    this.nodeCacheDirty = false;
  }

  private drawNodeBases(ctx: CanvasRenderingContext2D, groups: RenderGroup[]): void {
    if (groups.length === 0) return;
    const baseRadius = clamp(1.45 + Math.log2(this.viewport.scale + 1) * 0.66, 1.85, 5.8);
    const whiteHalo = baseRadius + 0.85;

    ctx.beginPath();
    for (const group of groups) {
      const x = group.x * this.viewport.scale + this.viewport.x;
      const y = group.y * this.viewport.scale + this.viewport.y;
      const radius = group.nodes.length > 1 ? whiteHalo + 0.8 : whiteHalo;
      if (!Number.isFinite(x + y)) continue;
      ctx.moveTo(x + radius, y);
      ctx.arc(x, y, radius, 0, Math.PI * 2);
    }
    ctx.fillStyle = 'rgba(255,255,255,0.9)';
    ctx.fill();

    const byCommunity = new Map<string, RenderGroup[]>();
    for (const group of groups) {
      const list = byCommunity.get(group.community) || [];
      list.push(group);
      byCommunity.set(group.community, list);
    }
    for (const [community, communityGroups] of byCommunity) {
      const focused = this.focusedCommunity === null || this.focusedCommunity === community;
      ctx.beginPath();
      for (const group of communityGroups) {
        const x = group.x * this.viewport.scale + this.viewport.x;
        const y = group.y * this.viewport.scale + this.viewport.y;
        const radius = group.nodes.length > 1 ? baseRadius + 0.9 : baseRadius;
        ctx.moveTo(x + radius, y);
        ctx.arc(x, y, radius, 0, Math.PI * 2);
      }
      ctx.fillStyle = hexToRgba(communityColor(community), focused ? 1 : 0.3);
      ctx.fill();
    }
  }

  private drawDynamicNodes(ctx: CanvasRenderingContext2D): void {
    if (this.dragExcludedNodeIds.size === 0) return;
    const groups = new Set<RenderGroup>();
    for (const id of this.dragExcludedNodeIds) {
      const group = this.groupsByNode.get(id);
      if (group) groups.add(group);
    }
    this.drawNodeBases(ctx, [...groups]);
  }

  private drawNodeOverlays(ctx: CanvasRenderingContext2D): void {
    if (this.groups.length === 0) return;
    const baseRadius = clamp(1.45 + Math.log2(this.viewport.scale + 1) * 0.66, 1.85, 5.8);
    for (const group of this.stackGroups) {
      const x = group.x * this.viewport.scale + this.viewport.x;
      const y = group.y * this.viewport.scale + this.viewport.y;
      const radius = baseRadius + 2.3;
      ctx.beginPath();
      ctx.arc(x, y, radius, 0, Math.PI * 2);
      ctx.strokeStyle = hexToRgba(communityColor(group.community), 0.9);
      ctx.lineWidth = 1.1;
      ctx.stroke();
    }

    const overlayGroups = new Set<RenderGroup>();
    for (const id of this.selectedNodeIds) {
      const group = this.groupsByNode.get(id);
      if (group) overlayGroups.add(group);
    }
    for (const id of this.hoveredNodeIds) {
      const group = this.groupsByNode.get(id);
      if (group) overlayGroups.add(group);
    }
    for (const group of overlayGroups) {
      const selected = group.ids.some((id) => this.selectedNodeIds.has(id));
      const hovered = group.ids.some((id) => this.hoveredNodeIds.has(id));
      if (!selected && !hovered) continue;
      const x = group.x * this.viewport.scale + this.viewport.x;
      const y = group.y * this.viewport.scale + this.viewport.y;
      const radius = baseRadius + (group.nodes.length > 1 ? 4.4 : 3.8);
      ctx.save();
      ctx.beginPath();
      ctx.arc(x, y, radius, 0, Math.PI * 2);
      ctx.strokeStyle = 'rgba(255,255,255,0.96)';
      ctx.lineWidth = selected ? 4.4 : 3.6;
      ctx.stroke();
      ctx.beginPath();
      ctx.arc(x, y, radius, 0, Math.PI * 2);
      ctx.strokeStyle = selected ? NODE_ACCENT : NODE_INK;
      ctx.lineWidth = selected ? 1.8 : 1.25;
      ctx.stroke();
      if (group.nodes.length > 1 && (selected || this.viewport.scale > 1.15)) {
        this.drawGroupCount(ctx, x, y, group.nodes.length, radius + 8);
      }
      ctx.restore();
    }
  }

  private drawGroupCount(ctx: CanvasRenderingContext2D, x: number, y: number, count: number, offset: number): void {
    const label = `×${count}`;
    const width = 21;
    const height = 14;
    const left = clamp(x - width / 2, 4, this.width - width - 4);
    const top = clamp(y - offset - height, 4, this.height - height - 4);
    ctx.beginPath();
    roundedRect(ctx, left, top, width, height, 7);
    ctx.fillStyle = 'rgba(23,47,42,0.94)';
    ctx.fill();
    ctx.font = '600 9px "Atlas CJK", "Noto Sans SC", "PingFang SC", system-ui, sans-serif';
    ctx.fillStyle = '#f8f3e9';
    ctx.textAlign = 'center';
    ctx.textBaseline = 'middle';
    ctx.fillText(label, left + width / 2, top + height / 2 + 0.3);
  }

  private drawDynamicCommunityLabels(ctx: CanvasRenderingContext2D): void {
    if (this.dragExcludedCommunities.size === 0) return;
    this.drawCommunityLabelsFor(ctx, this.hulls.filter((hull) => this.dragExcludedCommunities.has(hull.community)));
  }

  private drawCommunityLabelsFor(ctx: CanvasRenderingContext2D, hulls: CommunityHull[]): void {
    ctx.save();
    ctx.textAlign = 'left';
    ctx.textBaseline = 'middle';
    ctx.font = '600 10.5px "Atlas CJK", "Noto Sans SC", "PingFang SC", system-ui, sans-serif';
    for (const hull of hulls) {
      const focused = this.focusedCommunity === null || this.focusedCommunity === hull.community;
      const points = hull.points.map((point) => this.worldToScreen(point.x, point.y));
      if (points.length === 0) continue;
      const expanded = expandPoints(points, hull.count <= 2 ? 20 : 11);
      const bbox = boundsOf(expanded);
      if (bbox.width < 50 && this.focusedCommunity !== hull.community && hull.count <= 2) continue;
      if (bbox.width < 72 && hull.count > 8 && this.focusedCommunity !== hull.community) continue;
      const raw = hull.label ? `${hull.community} · ${hull.label}` : hull.community;
      const maxWidth = clamp(bbox.width + 24, 80, 182);
      const label = fitText(ctx, raw, maxWidth - 17);
      const textWidth = ctx.measureText(label).width;
      const pillWidth = Math.min(maxWidth, textWidth + 17);
      const pillHeight = 18;
      let left = bbox.left + 1;
      let top = Math.max(5, bbox.top - pillHeight - 5);
      if (top < 5) top = Math.min(this.height - pillHeight - 5, bbox.bottom + 5);
      left = clamp(left, 5, this.width - pillWidth - 5);
      top = clamp(top, 5, this.height - pillHeight - 5);
      ctx.globalAlpha = focused ? 0.96 : 0.34;
      ctx.beginPath();
      roundedRect(ctx, left, top, pillWidth, pillHeight, 6);
      ctx.fillStyle = 'rgba(252,251,247,0.92)';
      ctx.fill();
      ctx.strokeStyle = hexToRgba(hull.color, 0.42);
      ctx.lineWidth = 1;
      ctx.stroke();
      ctx.beginPath();
      ctx.arc(left + 7.5, top + pillHeight / 2, 2.5, 0, Math.PI * 2);
      ctx.fillStyle = hull.color;
      ctx.fill();
      ctx.fillStyle = '#243d37';
      ctx.fillText(label, left + 13, top + pillHeight / 2 + 0.2);
    }
    ctx.restore();
  }
}

function pointToSegmentDistance(px: number, py: number, ax: number, ay: number, bx: number, by: number): number {
  const dx = bx - ax;
  const dy = by - ay;
  const lengthSquared = dx * dx + dy * dy;
  if (lengthSquared === 0) return Math.hypot(px - ax, py - ay);
  const t = clamp(((px - ax) * dx + (py - ay) * dy) / lengthSquared, 0, 1);
  return Math.hypot(px - (ax + t * dx), py - (ay + t * dy));
}

function expandPoints(points: ScreenPoint[], padding: number): ScreenPoint[] {
  if (points.length === 0) return [];
  const center = centroid(points);
  return points.map((point) => {
    const dx = point.x - center.x;
    const dy = point.y - center.y;
    const length = Math.hypot(dx, dy);
    if (length < 0.001) return { x: point.x + padding, y: point.y };
    return { x: point.x + (dx / length) * padding, y: point.y + (dy / length) * padding };
  });
}

function centroid(points: ScreenPoint[]): ScreenPoint {
  let x = 0;
  let y = 0;
  for (const point of points) {
    x += point.x;
    y += point.y;
  }
  return { x: x / points.length, y: y / points.length };
}

function spreadRadius(points: ScreenPoint[]): number {
  const center = centroid(points);
  let radius = 0;
  for (const point of points) radius = Math.max(radius, Math.hypot(point.x - center.x, point.y - center.y));
  return radius;
}

function smoothPolygonPath(ctx: CanvasRenderingContext2D, points: ScreenPoint[]): void {
  if (points.length < 3) return;
  const first = points[0];
  const last = points[points.length - 1];
  ctx.moveTo((last.x + first.x) / 2, (last.y + first.y) / 2);
  for (let i = 0; i < points.length; i++) {
    const point = points[i];
    const next = points[(i + 1) % points.length];
    ctx.quadraticCurveTo(point.x, point.y, (point.x + next.x) / 2, (point.y + next.y) / 2);
  }
  ctx.closePath();
}

function boundsOf(points: ScreenPoint[]) {
  let left = Infinity;
  let top = Infinity;
  let right = -Infinity;
  let bottom = -Infinity;
  for (const point of points) {
    if (point.x < left) left = point.x;
    if (point.x > right) right = point.x;
    if (point.y < top) top = point.y;
    if (point.y > bottom) bottom = point.y;
  }
  return { left, top, right, bottom, width: right - left, height: bottom - top };
}

function roundedRect(ctx: CanvasRenderingContext2D, x: number, y: number, width: number, height: number, radius: number): void {
  const r = Math.min(radius, width / 2, height / 2);
  ctx.moveTo(x + r, y);
  ctx.arcTo(x + width, y, x + width, y + height, r);
  ctx.arcTo(x + width, y + height, x, y + height, r);
  ctx.arcTo(x, y + height, x, y, r);
  ctx.arcTo(x, y, x + width, y, r);
  ctx.closePath();
}

function fitText(ctx: CanvasRenderingContext2D, text: string, maxWidth: number): string {
  if (ctx.measureText(text).width <= maxWidth) return text;
  let low = 1;
  let high = text.length;
  while (low < high) {
    const middle = Math.ceil((low + high) / 2);
    const candidate = `${text.slice(0, middle)}…`;
    if (ctx.measureText(candidate).width <= maxWidth) low = middle;
    else high = middle - 1;
  }
  return `${text.slice(0, Math.max(1, low))}…`;
}

function hexToRgba(hex: string, alpha: number): string {
  const value = hex.replace('#', '');
  const normalized = value.length === 3 ? value.split('').map((char) => char + char).join('') : value;
  const number = Number.parseInt(normalized, 16);
  const red = (number >> 16) & 255;
  const green = (number >> 8) & 255;
  const blue = number & 255;
  return `rgba(${red}, ${green}, ${blue}, ${alpha})`;
}
