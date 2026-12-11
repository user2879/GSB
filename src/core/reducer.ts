import type { EditCommand, HistoryEntry, Placement, WorkbenchState } from './types';

export function createState(placements: Placement[]): WorkbenchState {
  const map: Record<string, Placement> = {};
  for (const placement of placements) map[placement.id] = { ...placement };
  return { placements: map, history: [], appliedGestures: [] };
}

function resequenceLayer(placements: Record<string, Placement>, layerId: string): void {
  const members = Object.values(placements)
    .filter((p) => p.layerId === layerId)
    .sort((a, b) => a.seq - b.seq);
  members.forEach((placement, index) => {
    placement.seq = index;
  });
}

export function applyCommand(state: WorkbenchState, command: EditCommand): WorkbenchState {
  if (state.appliedGestures.includes(command.gestureId)) return state;
  const placement = state.placements[command.placementId];
  if (!placement) return state;

  const before: Placement = { ...placement };
  const historyEntry: HistoryEntry = {
    gestureId: command.gestureId,
    type: command.type,
    placementId: command.placementId,
    at: command.at,
    fromX: before.x,
    fromY: before.y,
    toX: before.x,
    toY: before.y,
    fromLayer: before.layerId,
    toLayer: before.layerId,
  };

  if (command.type === 'drag') {
    if (typeof command.x !== 'number' || typeof command.y !== 'number') return state;
    placement.x = command.x;
    placement.y = command.y;
    historyEntry.toX = command.x;
    historyEntry.toY = command.y;
  } else if (command.type === 'moveLayer') {
    if (!command.layerId) return state;
    const sourceLayer = before.layerId;
    const targetLayer = command.layerId;
    placement.layerId = targetLayer;
    placement.seq = Number.MAX_SAFE_INTEGER;
    historyEntry.toLayer = targetLayer;
    resequenceLayer(state.placements, targetLayer);
    if (sourceLayer !== targetLayer) resequenceLayer(state.placements, sourceLayer);
  }

  return {
    placements: state.placements,
    history: [...state.history, historyEntry],
    appliedGestures: [...state.appliedGestures, command.gestureId],
  };
}

