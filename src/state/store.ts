import type { CueEntry, FixtureType, SceneData } from '../data/types';
import { isEmptyPosition } from '../data/scene';

export interface Assignment extends CueEntry {}

export type StoreEvent =
  | { type: 'cue'; cueId: string }
  | { type: 'entry'; key: string }
  | { type: 'pending'; positionId: number | null }
  | { type: 'selection'; positionId: number | null }
  | { type: 'reset' };

type Listener = (event: StoreEvent) => void;

export function entryKey(cueId: string, positionId: number): string {
  return `${cueId}#${positionId}`;
}

export class SceneStore {
  readonly scene: SceneData;
  private assignments = new Map<string, Assignment>();
  private listeners = new Set<Listener>();
  currentCueId: string;
  pendingPositionId: number | null = null;
  selectedPositionId: number | null = null;

  constructor(scene: SceneData) {
    this.scene = scene;
    const initial = scene.cues.find((cue) => cue.entries.length >= 20) ?? scene.cues[0];
    this.currentCueId = initial?.id ?? '';
    for (const cue of scene.cues) {
      for (const entry of cue.entries) {
        this.assignments.set(entryKey(cue.id, entry.positionId), { ...entry });
      }
    }
  }

  subscribe(listener: Listener): () => void {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  private emit(event: StoreEvent): void {
    for (const listener of this.listeners) listener(event);
  }

  get currentCue() {
    return this.scene.cues.find((cue) => cue.id === this.currentCueId) ?? this.scene.cues[0];
  }

  getEntry(cueId: string, positionId: number): Assignment | undefined {
    return this.assignments.get(entryKey(cueId, positionId));
  }

  getEntryForCurrent(positionId: number): Assignment | undefined {
    return this.getEntry(this.currentCueId, positionId);
  }

  isEmpty(positionId: number): boolean {
    return isEmptyPosition(positionId);
  }

  fixtureById(fixtureId: string): FixtureType | undefined {
    return this.scene.fixtures.find((fixture) => fixture.id === fixtureId);
  }

  setCue(cueId: string): void {
    if (cueId === this.currentCueId) return;
    this.currentCueId = cueId;
    this.pendingPositionId = null;
    this.selectedPositionId = null;
    this.emit({ type: 'cue', cueId });
  }

  setPending(positionId: number | null): void {
    if (positionId === this.pendingPositionId) return;
    this.pendingPositionId = positionId;
    this.emit({ type: 'pending', positionId });
  }

  select(positionId: number | null): void {
    if (positionId === this.selectedPositionId) return;
    this.selectedPositionId = positionId;
    this.emit({ type: 'selection', positionId });
  }

  canDrop(positionId: number): boolean {
    return !this.isEmpty(positionId);
  }

  // 拖放落地：空灯位永远拒绝；返回 false 表示本次放置无效
  dropFixture(positionId: number, fixtureId: string): boolean {
    if (!this.canDrop(positionId)) {
      this.setPending(null);
      return false;
    }
    const fixture = this.fixtureById(fixtureId);
    if (!fixture) return false;
    const key = entryKey(this.currentCueId, positionId);
    const existing = this.assignments.get(key);
    this.assignments.set(key, {
      cueId: this.currentCueId,
      positionId,
      fixtureId,
      colorTemp: existing?.colorTemp ?? fixture.defaultColorTemp,
      beamAngle: existing?.beamAngle ?? fixture.defaultBeamAngle,
    });
    this.pendingPositionId = null;
    this.selectedPositionId = positionId;
    this.emit({ type: 'pending', positionId: null });
    this.emit({ type: 'entry', key });
    this.emit({ type: 'selection', positionId });
    return true;
  }

  updateColorTemp(positionId: number, kelvin: number): boolean {
    const key = entryKey(this.currentCueId, positionId);
    const entry = this.assignments.get(key);
    if (!entry) return false;
    entry.colorTemp = kelvin;
    this.emit({ type: 'entry', key });
    return true;
  }

  updateBeamAngle(positionId: number, angle: number): boolean {
    const key = entryKey(this.currentCueId, positionId);
    const entry = this.assignments.get(key);
    if (!entry) return false;
    entry.beamAngle = angle;
    this.emit({ type: 'entry', key });
    return true;
  }

  searchByPosition(positionId: number): Assignment[] {
    const result: Assignment[] = [];
    for (const cue of this.scene.cues) {
      const entry = this.assignments.get(entryKey(cue.id, positionId));
      if (entry) result.push({ ...entry });
    }
    return result;
  }

  searchByCue(cueId: string): Assignment[] {
    const result: Assignment[] = [];
    for (const position of this.scene.positions) {
      const entry = this.assignments.get(entryKey(cueId, position.id));
      if (entry) result.push({ ...entry });
    }
    return result;
  }

  search(query: { cueId?: string; positionId?: number }): Assignment[] {
    const { cueId, positionId } = query;
    if (cueId !== undefined && positionId !== undefined) {
      const entry = this.assignments.get(entryKey(cueId, positionId));
      return entry ? [{ ...entry }] : [];
    }
    if (cueId !== undefined) return this.searchByCue(cueId);
    if (positionId !== undefined) return this.searchByPosition(positionId);
    return [];
  }
}
