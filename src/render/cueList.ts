import type { SceneStore } from '../state/store';

export function buildCueList(store: SceneStore, onCueChange: () => void): HTMLElement {
  const panel = document.createElement('section');
  panel.className = 'panel cue-panel';
  panel.innerHTML = '<h2>Cue 表</h2>';
  const list = document.createElement('div');
  list.className = 'cue-list';
  for (const cue of store.scene.cues) {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'cue-item';
    button.dataset.cueId = cue.id;
    button.innerHTML = `<span class="cue-item-id">${cue.id}</span>
      <span class="cue-item-name">${cue.name}</span>
      <span class="cue-item-count">${cue.entries.length} 盏</span>`;
    button.addEventListener('click', () => {
      store.setCue(cue.id);
      onCueChange();
    });
    list.appendChild(button);
  }
  panel.appendChild(list);
  store.subscribe((event) => {
    if (event.type !== 'cue') return;
    for (const item of list.querySelectorAll('.cue-item')) {
      item.classList.toggle('active', item.getAttribute('data-cue-id') === store.currentCueId);
    }
  });
  return panel;
}
