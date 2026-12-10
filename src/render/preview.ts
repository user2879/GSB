import type { FixtureKind } from '../data/types';
import type { SceneStore } from '../state/store';
import { colorTempToCss, contrastText, colorTempToRgb } from './color';

const SVG_NS = 'http://www.w3.org/2000/svg';
const BEAM_LENGTH = 78;
const SLOT_RADIUS = 11;
const HIT_RADIUS = 7;

export type NodeState = 'empty' | 'idle' | 'active' | 'pending';

function svgEl<K extends keyof SVGElementTagNameMap>(
  tag: K,
  attrs: Record<string, string | number>,
): SVGElementTagNameMap[K] {
  const node = document.createElementNS(SVG_NS, tag);
  for (const [key, value] of Object.entries(attrs)) {
    node.setAttribute(key, String(value));
  }
  return node;
}

interface PositionNode {
  group: SVGGElement;
  slot: SVGCircleElement;
  fill: SVGCircleElement;
  icon: SVGUseElement;
  beam: SVGPathElement;
  idLabel: SVGTextElement;
  colorLabel: SVGTextElement;
  pendingRing: SVGCircleElement;
  pendingLabel: SVGTextElement;
  selectRing: SVGCircleElement;
  hit: SVGCircleElement;
}

const ICON_PATHS: Record<FixtureKind, string> = {
  spot: 'M12 4 L18 14 L6 14 Z M9 17 h6',
  fresnel: 'M5 12 a7 7 0 1 0 14 0 a7 7 0 1 0 -14 0 M8.5 10 h7 M8 13.5 h8',
  profile: 'M4 8 h16 v8 h-16 z M9 11 h6 v3 h-6 z M11 16 v3 M13 16 v3',
  wash: 'M6 6 h4 v4 h-4 z M14 6 h4 v4 h-4 z M6 14 h4 v4 h-4 z M14 14 h4 v4 h-4 z',
  beam: 'M12 3 v6 M4 7 l4 4 M20 7 l-4 4 M12 13 a4 4 0 1 0 0.1 0',
  led: 'M4 7 h16 v10 h-16 z M8 10.5 h2 v3 h-2 z M14 10.5 h2 v3 h-2 z',
};

export class PreviewRenderer {
  private nodes = new Map<number, PositionNode>();
  private cueNameText: SVGTextElement | null = null;
  private cueMetaText: SVGTextElement | null = null;

  constructor(
    private readonly svg: SVGSVGElement,
    private readonly store: SceneStore,
  ) {}

  async mount(): Promise<void> {
    this.svg.setAttribute('viewBox', '0 0 1000 720');
    this.svg.setAttribute('preserveAspectRatio', 'xMidYMid meet');
    this.svg.setAttribute('role', 'img');
    this.svg.setAttribute('aria-label', '灯位预览舞台');
    this.buildDefs();
    this.buildStage();
    await this.buildNodes();
    this.buildCueLabel();
    this.renderCue();
  }

  private yieldToMain(): Promise<void> {
    return new Promise((resolve) => setTimeout(resolve, 0));
  }

  private buildDefs(): void {
    const defs = svgEl('defs', {});
    for (const [kind, pathData] of Object.entries(ICON_PATHS)) {
      const symbol = svgEl('symbol', { id: `icon-${kind}`, viewBox: '0 0 24 24' });
      const path = svgEl('path', {
        d: pathData,
        fill: 'none',
        stroke: 'currentColor',
        'stroke-width': 1.8,
        'stroke-linecap': 'round',
        'stroke-linejoin': 'round',
      });
      symbol.appendChild(path);
      defs.appendChild(symbol);
    }
    this.svg.appendChild(defs);
  }

  private buildStage(): void {
    const background = svgEl('rect', {
      x: 0,
      y: 0,
      width: 1000,
      height: 720,
      rx: 12,
      class: 'stage-bg',
    });
    this.svg.appendChild(background);
    const gridGroup = svgEl('g', { class: 'stage-grid' });
    for (let x = 40; x < 1000; x += 80) {
      gridGroup.appendChild(svgEl('line', { x1: x, y1: 0, x2: x, y2: 720 }));
    }
    for (let y = 60; y < 720; y += 120) {
      gridGroup.appendChild(svgEl('line', { x1: 0, y1: y, x2: 1000, y2: y }));
    }
    this.svg.appendChild(gridGroup);
  }

  private buildCueLabel(): void {
    this.cueNameText = svgEl('text', { x: 984, y: 26, class: 'cue-name-text', 'text-anchor': 'end' });
    this.cueMetaText = svgEl('text', { x: 984, y: 46, class: 'cue-meta-text', 'text-anchor': 'end' });
    this.svg.appendChild(this.cueNameText);
    this.svg.appendChild(this.cueMetaText);
  }

  private async buildNodes(): Promise<void> {
    const layer = svgEl('g', { class: 'position-layer' });
    for (let index = 0; index < this.store.scene.positions.length; index += 1) {
      if (index > 0 && index % 60 === 0) {
        this.svg.appendChild(layer);
        await this.yieldToMain();
      }
      const position = this.store.scene.positions[index];
      const group = svgEl('g', {
        class: 'position-node',
        transform: `translate(${position.x} ${position.y})`,
        'data-position-id': position.id,
        'data-state': 'idle',
      });
      const beam = svgEl('path', { class: 'beam-cone', visibility: 'hidden' });
      const slot = svgEl('circle', { class: 'slot-ring', r: SLOT_RADIUS });
      const fill = svgEl('circle', { class: 'slot-fill', r: SLOT_RADIUS - 2, visibility: 'hidden' });
      const icon = svgEl('use', { class: 'slot-icon', width: 15, height: 15, x: -7.5, y: -7.5, visibility: 'hidden' });
      const idLabel = svgEl('text', { class: 'position-id-label', y: -SLOT_RADIUS - 6, 'text-anchor': 'middle' });
      idLabel.textContent = `P${position.id}`;
      const colorLabel = svgEl('text', { class: 'color-temp-label', y: SLOT_RADIUS + 13, 'text-anchor': 'middle', visibility: 'hidden' });
      const pendingRing = svgEl('circle', { class: 'pending-ring', r: SLOT_RADIUS + 3, visibility: 'hidden' });
      const pendingLabel = svgEl('text', { class: 'pending-label', y: -SLOT_RADIUS - 18, 'text-anchor': 'middle', visibility: 'hidden' });
      pendingLabel.textContent = '放置中';
      const selectRing = svgEl('circle', { class: 'select-ring', r: SLOT_RADIUS + 6, visibility: 'hidden' });
      const hit = svgEl('circle', { class: 'hit-area', r: HIT_RADIUS });
      hit.setAttribute('data-position-id', String(position.id));
      group.append(beam, slot, fill, icon, idLabel, colorLabel, pendingRing, pendingLabel, selectRing, hit);
      layer.appendChild(group);
      this.nodes.set(position.id, {
        group, slot, fill, icon, beam, idLabel, colorLabel, pendingRing, pendingLabel, selectRing, hit,
      });
    }
    this.svg.appendChild(layer);
  }

  positionFromEvent(event: PointerEvent | DragEvent): number | null {
    const target = (event.target as Element | null)?.closest?.('[data-position-id]');
    if (!target) return null;
    const raw = target.getAttribute('data-position-id');
    return raw === null ? null : Number(raw);
  }

  private beamPath(angle: number): string {
    const halfWidth = Math.tan((angle * Math.PI) / 180 / 2) * BEAM_LENGTH;
    return `M0 0 L${(-halfWidth).toFixed(2)} ${BEAM_LENGTH} L${halfWidth.toFixed(2)} ${BEAM_LENGTH} Z`;
  }

  updateEntry(key: string): void {
    const [cueId, rawPosition] = key.split('#');
    if (cueId !== this.store.currentCueId) return;
    this.renderNode(Number(rawPosition));
  }

  updatePending(): void {
    for (const positionId of this.nodes.keys()) this.renderNode(positionId);
  }

  updateSelection(): void {
    for (const positionId of this.nodes.keys()) this.renderNode(positionId);
  }

  renderCue(): void {
    if (this.cueNameText && this.cueMetaText) {
      const cue = this.store.currentCue;
      this.cueNameText.textContent = cue.name;
      this.cueMetaText.textContent = `${cue.entries.length} 盏 · ${cue.id}`;
    }
    for (const positionId of this.nodes.keys()) this.renderNode(positionId);
  }

  private renderNode(positionId: number): void {
    const node = this.nodes.get(positionId);
    if (!node) return;
    const isEmpty = this.store.isEmpty(positionId);
    const entry = this.store.getEntryForCurrent(positionId);
    const isPending = this.store.pendingPositionId === positionId;
    const isSelected = this.store.selectedPositionId === positionId;

    node.pendingRing.setAttribute('visibility', isPending ? 'visible' : 'hidden');
    node.pendingLabel.setAttribute('visibility', isPending ? 'visible' : 'hidden');
    node.selectRing.setAttribute('visibility', isSelected ? 'visible' : 'hidden');

    if (isEmpty) {
      node.group.setAttribute('data-state', 'empty');
      node.group.removeAttribute('data-fixture-id');
      node.group.removeAttribute('data-color-temp');
      node.group.removeAttribute('data-beam-angle');
      node.slot.setAttribute('class', 'slot-ring slot-empty');
      node.fill.setAttribute('visibility', 'hidden');
      node.icon.setAttribute('visibility', 'hidden');
      node.beam.setAttribute('visibility', 'hidden');
      node.colorLabel.setAttribute('visibility', 'hidden');
      node.idLabel.textContent = `P${positionId} 空位`;
      return;
    }

    node.idLabel.textContent = `P${positionId}`;
    if (!entry) {
      node.group.setAttribute('data-state', isPending ? 'pending' : 'idle');
      node.group.removeAttribute('data-fixture-id');
      node.group.removeAttribute('data-color-temp');
      node.group.removeAttribute('data-beam-angle');
      node.slot.setAttribute('class', 'slot-ring slot-idle');
      node.fill.setAttribute('visibility', 'hidden');
      node.icon.setAttribute('visibility', 'hidden');
      node.beam.setAttribute('visibility', 'hidden');
      node.colorLabel.setAttribute('visibility', 'hidden');
      return;
    }

    const fixture = this.store.fixtureById(entry.fixtureId);
    const state: NodeState = isPending ? 'pending' : 'active';
    node.group.setAttribute('data-state', state);
    node.group.setAttribute('data-cue-id', entry.cueId);
    node.group.setAttribute('data-fixture-id', entry.fixtureId);
    node.group.setAttribute('data-color-temp', String(entry.colorTemp));
    node.group.setAttribute('data-beam-angle', String(entry.beamAngle));
    node.slot.setAttribute('class', 'slot-ring slot-active');
    const rgb = colorTempToRgb(entry.colorTemp);
    const fillColor = colorTempToCss(entry.colorTemp);
    node.fill.setAttribute('visibility', 'visible');
    node.fill.setAttribute('fill', fillColor);
    node.icon.setAttribute('href', `#icon-${fixture?.kind ?? 'spot'}`);
    node.icon.setAttribute('visibility', 'visible');
    node.icon.style.color = contrastText(rgb);
    node.beam.setAttribute('d', this.beamPath(entry.beamAngle));
    node.beam.setAttribute('fill', colorTempToCss(entry.colorTemp, 0.22));
    node.beam.setAttribute('visibility', 'visible');
    node.colorLabel.textContent = `${entry.colorTemp}K · ${entry.beamAngle}°`;
    node.colorLabel.setAttribute('visibility', 'visible');
    node.colorLabel.setAttribute('fill', fillColor);
  }

  visibleActiveFixtureCount(): number {
    const svgRect = this.svg.getBoundingClientRect();
    let count = 0;
    for (const [positionId, node] of this.nodes) {
      if (node.group.getAttribute('data-state') !== 'active') continue;
      const rect = node.group.getBoundingClientRect();
      const inView =
        rect.bottom > svgRect.top &&
        rect.top < svgRect.bottom &&
        rect.right > svgRect.left &&
        rect.left < svgRect.right;
      if (inView) count += 1;
      void positionId;
    }
    return count;
  }

  nodeGroup(positionId: number): SVGGElement | undefined {
    return this.nodes.get(positionId)?.group;
  }
}
