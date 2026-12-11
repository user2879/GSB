import type { WorkbenchStore } from './store';
import type { EditCommand, Point } from './types';

export interface BusDeps {
  clientToWorld: (clientX: number, clientY: number) => Point;
  store: WorkbenchStore;
  now: () => number;
}

interface ActiveGesture {
  gestureId: string;
  placementId: string;
  latestX: number;
  latestY: number;
}

export class InputBus {
  status: 'booting' | 'ready' = 'booting';
  private queued: EditCommand[] = [];
  private gestures = new Map<number, ActiveGesture>();
  private counter = 0;
  deps: BusDeps | null = null;

  setDeps(deps: BusDeps): void {
    this.deps = deps;
  }

  private nextGestureId(): string {
    this.counter += 1;
    return `ptr-${this.counter}`;
  }

  enqueue(command: EditCommand): void {
    if (this.status === 'ready' && this.deps) {
      this.deps.store.run(command);
    } else {
      this.queued.push(command);
    }
  }

  begin(pointerId: number, placementId: string, clientX: number, clientY: number): string | null {
    if (!this.deps) return null;
    const gestureId = this.nextGestureId();
    this.gestures.set(pointerId, {
      gestureId,
      placementId,
      latestX: clientX,
      latestY: clientY,
    });
    return gestureId;
  }

  move(pointerId: number, clientX: number, clientY: number): void {
    const gesture = this.gestures.get(pointerId);
    if (!gesture) return;
    gesture.latestX = clientX;
    gesture.latestY = clientY;
  }

  end(pointerId: number): string | null {
    const gesture = this.gestures.get(pointerId);
    if (!gesture || !this.deps) return null;
    this.gestures.delete(pointerId);
    const world = this.deps.clientToWorld(gesture.latestX, gesture.latestY);
    const command: EditCommand = {
      type: 'drag',
      gestureId: gesture.gestureId,
      placementId: gesture.placementId,
      at: this.deps.now(),
      x: world.x,
      y: world.y,
    };
    this.enqueue(command);
    return gesture.gestureId;
  }

  cancel(pointerId: number): void {
    this.gestures.delete(pointerId);
  }

  ready(): EditCommand[] {
    if (this.status === 'ready') return [];
    this.status = 'ready';
    const pending = this.queued;
    this.queued = [];
    if (!this.deps) return pending;
    for (const command of pending) this.deps.store.run(command);
    return pending;
  }

  get queuedCount(): number {
    return this.queued.length;
  }
}
