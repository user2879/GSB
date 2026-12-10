import type { FixtureType } from '../data/types';
import type { DragController } from '../interaction/drag';

export function buildFixtureLibrary(fixtures: FixtureType[], drag: DragController): HTMLElement {
  const panel = document.createElement('section');
  panel.className = 'panel fixture-panel';
  panel.innerHTML = '<h2>灯具库</h2>';
  const list = document.createElement('div');
  list.className = 'fixture-list';
  for (const fixture of fixtures) {
    const item = document.createElement('div');
    item.className = 'fixture-item';
    item.dataset.fixtureId = fixture.id;
    item.setAttribute('role', 'button');
    item.setAttribute('tabindex', '0');
    item.setAttribute('aria-grabbed', 'false');
    item.setAttribute('aria-label', `${fixture.name}，拖到灯位放置`);
    item.innerHTML = `
      <svg class="fixture-item-icon" viewBox="0 0 24 24" aria-hidden="true">
        <use href="#icon-${fixture.kind}"></use>
      </svg>
      <span class="fixture-item-name">${fixture.name}</span>
      <span class="fixture-item-meta">${fixture.id} · ${fixture.defaultColorTemp}K</span>`;
    drag.attach(item, fixture.id);
    item.addEventListener('keydown', (event) => {
      if (event.key === 'Enter' || event.key === ' ') {
        event.preventDefault();
        item.classList.toggle('armed');
      }
    });
    list.appendChild(item);
  }
  panel.appendChild(list);
  return panel;
}
