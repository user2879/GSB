export interface GraphNode {
  id: string;
  name: string;
  type: string;
  x: number;
  y: number;
  community: string;
  communityLabel?: string;
  label?: string;
}

export interface GraphEdge {
  id: string;
  source: string;
  target: string;
  strength: number;
}

export interface GraphData {
  id: string;
  name: string;
  description?: string;
  nodes: GraphNode[];
  edges: GraphEdge[];
}

export interface GraphCatalogEntry {
  id: string;
  name: string;
  description: string;
  nodeCount: number;
  edgeCount: number;
  communityCount: number;
  eyebrow?: string;
  variant?: string;
}

export interface GraphCatalog {
  generatedAt: string;
  graphs: GraphCatalogEntry[];
}

export interface Viewport {
  scale: number;
  x: number;
  y: number;
}

export interface FilterState {
  types: string[];
  minStrength: number;
  maxStrength: number;
}

export interface ScreenPoint {
  x: number;
  y: number;
}

export interface WorldPoint {
  x: number;
  y: number;
}

export interface RenderGroup {
  key: string;
  x: number;
  y: number;
  nodes: GraphNode[];
  ids: string[];
  community: string;
  color: string;
}

export interface CommunityHull {
  community: string;
  label: string;
  color: string;
  points: WorldPoint[];
  count: number;
}

export interface RenderStats {
  nodes: number;
  edges: number;
  groups: number;
  drawMs: number;
  viewport: Viewport;
}

export interface HistoryActionMove {
  kind: 'move';
  moves: Array<{ id: string; fromX: number; fromY: number; toX: number; toY: number }>;
}

export interface HistoryActionDeleteEdge {
  kind: 'delete-edge';
  edge: GraphEdge;
  index: number;
}

export interface HistoryActionFilter {
  kind: 'filter';
  before: FilterState;
  after: FilterState;
}

export type HistoryAction = HistoryActionMove | HistoryActionDeleteEdge | HistoryActionFilter;

export interface WorkbenchSession {
  data: GraphData;
  filter: FilterState;
  types: Array<{ type: string; count: number }>;
  communities: Array<{ id: string; label: string; count: number }>;
  history: HistoryAction[];
  redo: HistoryAction[];
  selectedNodeIds: string[];
  selectedEdgeId: string | null;
  focusedCommunity: string | null;
}

export interface WorkbenchMetrics {
  renders: number;
  pendingFrames: number;
  lastFrameMs: number;
  frameIntervals: number[];
  longTasks: number[];
  dragLatencies: number[];
  visibleNodes: number;
  visibleEdges: number;
  idle: boolean;
}
