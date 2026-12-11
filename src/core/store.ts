import { applyCommand, createState } from './reducer';
import type { EditCommand, Placement, WorkbenchState } from './types';

type Listener = () => void;

export class WorkbenchStore {
  state: WorkbenchState;
  private listeners = new Set<Listener>();

  constructor(initial: Placement[]) {
    this.state = createState(initial);
  }

  subscribe(listener: Listener): () => void {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  private emit(): void {
    this.listeners.forEach((listener) => listener());
  }

  run(command: EditCommand): boolean {
    const next = applyCommand(this.state, command);
    if (next === this.state) return false;
    this.state = next;
    this.emit();
    return true;
  }
}

export class ViewStore {
  layerId: string;
  private listeners = new Set<Listener>();

  constructor(initialLayerId: string) {
    this.layerId = initialLayerId;
  }

  subscribe(listener: Listener): () => void {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  setLayer(layerId: string): void {
    if (this.layerId === layerId) return;
    this.layerId = layerId;
    this.listeners.forEach((listener) => listener());
  }
}
