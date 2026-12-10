import type { SceneStore } from '../state/store';

export function buildPositionList(store: SceneStore): HTMLElement {
  const panel = document.createElement('section');
  panel.className = 'panel position-panel';
  panel.innerHTML = '<h2>灯位图</h2>';
  const list = document.createElement('div');
  list.className = 'position-list';
  for (const position of store.scene.positions) {
    const row = document.createElement('div');
    row.className = 'position-row';
    row.dataset.positionId = String(position.id);
    const empty = store.isEmpty(position.id);
    row.classList.toggle('empty', empty);
    row.innerHTML = `<span class="position-row-id">P${position.id}</span>
      <span class="position-row-coord">(${position.x}, ${position.y})</span>
      <span class="position-row-flag">${empty ? '空灯位' : '可布灯'}</span>`;
    list.appendChild(row);
  }
  panel.appendChild(list);
  return panel;
}
