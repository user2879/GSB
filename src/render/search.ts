import type { Assignment, SceneStore } from '../state/store';

export function buildSearch(store: SceneStore): HTMLElement {
  const panel = document.createElement('section');
  panel.className = 'panel search-panel';
  panel.innerHTML = '<h2>归属检索</h2>';
  const form = document.createElement('form');
  form.className = 'search-form';
  form.innerHTML = `
    <label>Cue 编号
      <input data-role="cue" type="text" placeholder="如 C001" />
    </label>
    <label>灯位编号
      <input data-role="pos" type="number" min="0" placeholder="如 12" />
    </label>
    <button type="submit">检索</button>`;
  const result = document.createElement('div');
  result.className = 'search-result';
  result.dataset.role = 'result';
  result.textContent = '输入 Cue 编号和/或灯位编号后检索';
  form.appendChild(result);
  form.addEventListener('submit', (event) => {
    event.preventDefault();
    const cueInput = form.querySelector('[data-role="cue"]') as HTMLInputElement;
    const posInput = form.querySelector('[data-role="pos"]') as HTMLInputElement;
    const cueRaw = cueInput.value.trim().toUpperCase();
    const posRaw = posInput.value.trim();
    const cueId = cueRaw === '' ? undefined : cueRaw;
    const positionId = posRaw === '' ? undefined : Number(posRaw);
    if (cueId === undefined && positionId === undefined) {
      result.textContent = '请至少输入一个检索条件';
      return;
    }
    const entries = store.search({ cueId, positionId });
    renderResult(result, entries);
  });
  panel.appendChild(form);
  return panel;
}

function renderResult(container: HTMLElement, entries: Assignment[]): void {
  container.innerHTML = '';
  if (entries.length === 0) {
    container.textContent = '无匹配记录';
    return;
  }
  const summary = document.createElement('p');
  summary.className = 'search-summary';
  summary.textContent = `${entries.length} 条归属记录`;
  container.appendChild(summary);
  for (const entry of entries) {
    const row = document.createElement('div');
    row.className = 'search-row';
    row.dataset.cueId = entry.cueId;
    row.dataset.positionId = String(entry.positionId);
    row.dataset.fixtureId = entry.fixtureId;
    row.dataset.colorTemp = String(entry.colorTemp);
    row.dataset.beamAngle = String(entry.beamAngle);
    row.innerHTML = `<span>${entry.cueId}</span><span>P${entry.positionId}</span>
      <span>${entry.fixtureId}</span><span>${entry.colorTemp}K</span><span>${entry.beamAngle}°</span>`;
    container.appendChild(row);
  }
}
