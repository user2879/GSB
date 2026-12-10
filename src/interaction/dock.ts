import type { SceneStore } from '../state/store';

const VB_WIDTH = 1000;
const VB_HEIGHT = 720;
const SLOT_RADIUS = 11;

export class DragDock {
  private root: HTMLElement;
  private svg: SVGSVGElement;
  private hitMap = new Map<SVGCircleElement, number>();
  private visible = false;

  constructor(private readonly store: SceneStore) {
    this.root = document.createElement('div');
    this.root.className = 'drag-dock';
    this.root.setAttribute('aria-hidden', 'true');
    this.svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    this.svg.setAttribute('viewBox', `0 0 ${VB_WIDTH} ${VB_HEIGHT}`);
    this.svg.setAttribute('preserveAspectRatio', 'xMidYMid meet');
    this.build();
    this.root.appendChild(this.svg);
    document.body.appendChild(this.root);
  }

  private build(): void {
    const ns = 'http://www.w3.org/2000/svg';
    const bg = document.createElementNS(ns, 'rect');
    bg.setAttribute('x', '0');
    bg.setAttribute('y', '0');
    bg.setAttribute('width', String(VB_WIDTH));
    bg.setAttribute('height', String(VB_HEIGHT));
    bg.setAttribute('class', 'dock-bg');
    this.svg.appendChild(bg);
    for (const position of this.store.scene.positions) {
      const circle = document.createElementNS(ns, 'circle');
      circle.setAttribute('cx', String(position.x));
      circle.setAttribute('cy', String(position.y));
      circle.setAttribute('r', String(SLOT_RADIUS));
      circle.setAttribute('class', this.store.isEmpty(position.id) ? 'dock-slot dock-empty' : 'dock-slot');
      circle.dataset.positionId = String(position.id);
      this.hitMap.set(circle, position.id);
      this.svg.appendChild(circle);
      const label = document.createElementNS(ns, 'text');
      label.setAttribute('x', String(position.x));
      label.setAttribute('y', String(position.y - SLOT_RADIUS - 4));
      label.setAttribute('class', 'dock-label');
      label.setAttribute('text-anchor', 'middle');
      label.textContent = String(position.id);
      this.svg.appendChild(label);
    }
  }

  show(): void {
    if (this.visible) return;
    this.visible = true;
    this.root.classList.add('open');
  }

  hide(): void {
    if (!this.visible) return;
    this.visible = false;
    this.root.classList.remove('open');
    this.refresh(null);
  }

  get isOpen(): boolean {
    return this.visible;
  }

  hitTest(clientX: number, clientY: number): number | null {
    if (!this.visible) return null;
    const elements = document.elementsFromPoint(clientX, clientY);
    for (const element of elements) {
      if (element instanceof SVGCircleElement && this.hitMap.has(element)) {
        const positionId = this.hitMap.get(element) ?? null;
        if (positionId !== null && this.store.canDrop(positionId)) return positionId;
        return null;
      }
    }
    return null;
  }

  refresh(pendingPositionId: number | null): void {
    for (const [circle, positionId] of this.hitMap) {
      circle.classList.toggle('dock-pending', positionId === pendingPositionId);
    }
  }
}
