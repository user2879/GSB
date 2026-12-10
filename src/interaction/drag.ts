import type { SceneStore } from '../state/store';
import type { PreviewRenderer } from '../render/preview';
import { metrics } from '../perf/metrics';
import { DragDock } from './dock';

interface DragSession {
  fixtureId: string;
  ghost: HTMLElement;
  pointerId: number;
  lastPositionId: number | null;
}

const NARROW_VIEWPORT = 900;

export class DragController {
  private session: DragSession | null = null;
  private readonly dock: DragDock;

  constructor(
    private readonly store: SceneStore,
    private readonly renderer: PreviewRenderer,
    private readonly svg: SVGSVGElement,
  ) {
    this.dock = new DragDock(store);
  }

  private get narrow(): boolean {
    return window.innerWidth <= NARROW_VIEWPORT;
  }

  attach(source: HTMLElement, fixtureId: string): void {
    source.addEventListener('pointerdown', (event) => this.onPointerDown(event, fixtureId));
    source.setAttribute('draggable', 'false');
  }

  private onPointerDown(event: PointerEvent, fixtureId: string): void {
    if (event.button !== 0 && event.pointerType === 'mouse') return;
    event.preventDefault();
    const source = event.currentTarget as HTMLElement;
    const ghost = source.cloneNode(true) as HTMLElement;
    ghost.classList.add('drag-ghost');
    ghost.style.pointerEvents = 'none';
    ghost.style.left = `${event.clientX}px`;
    ghost.style.top = `${event.clientY}px`;
    document.body.appendChild(ghost);
    this.session = { fixtureId, ghost, pointerId: event.pointerId, lastPositionId: null };
    if (this.narrow) this.dock.show();
    window.addEventListener('pointermove', this.onPointerMove);
    window.addEventListener('pointerup', this.onPointerUp);
    window.addEventListener('pointercancel', this.onPointerCancel);
  }

  private hitPosition(clientX: number, clientY: number): number | null {
    const dockHit = this.dock.hitTest(clientX, clientY);
    if (dockHit !== null) return dockHit;
    const elements = document.elementsFromPoint(clientX, clientY);
    for (const element of elements) {
      if (element.classList?.contains('drag-ghost')) continue;
      const hit = element.closest?.('[data-position-id]');
      if (!hit || !this.svg.contains(hit)) continue;
      const raw = hit.getAttribute('data-position-id');
      if (raw === null) continue;
      const positionId = Number(raw);
      if (this.store.scene.positions.some((position) => position.id === positionId) && this.store.canDrop(positionId)) {
        return positionId;
      }
    }
    return null;
  }

  private onPointerMove = (event: PointerEvent): void => {
    const session = this.session;
    if (!session || event.pointerId !== session.pointerId) return;
    session.ghost.style.left = `${event.clientX}px`;
    session.ghost.style.top = `${event.clientY}px`;
    const positionId = this.hitPosition(event.clientX, event.clientY);
    if (positionId !== session.lastPositionId) {
      session.lastPositionId = positionId;
      this.store.setPending(positionId);
      this.renderer.updatePending();
      this.dock.refresh(positionId);
    }
  };

  private finish(event: PointerEvent, canceled: boolean): void {
    const session = this.session;
    if (!session || event.pointerId !== session.pointerId) return;
    window.removeEventListener('pointermove', this.onPointerMove);
    window.removeEventListener('pointerup', this.onPointerUp);
    window.removeEventListener('pointercancel', this.onPointerCancel);
    session.ghost.remove();
    const positionId = canceled ? null : this.hitPosition(event.clientX, event.clientY);
    this.dock.hide();
    this.store.setPending(null);
    if (positionId !== null && this.store.canDrop(positionId)) {
      const start = performance.now();
      this.store.dropFixture(positionId, session.fixtureId);
      this.renderer.updatePending();
      this.renderer.updateEntry(`${this.store.currentCueId}#${positionId}`);
      metrics.recordDrop(performance.now() - start);
    } else {
      this.renderer.updatePending();
    }
    this.session = null;
  }

  private onPointerUp = (event: PointerEvent): void => this.finish(event, false);
  private onPointerCancel = (event: PointerEvent): void => this.finish(event, true);
}
