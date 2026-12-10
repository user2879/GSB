import type { SceneStore } from '../state/store';
import type { PreviewRenderer } from './preview';
import { colorTempToCss } from './color';
import { metrics } from '../perf/metrics';

const PRESET_TEMPS = [2700, 3200, 4000, 5600, 6500, 8000];
const PRESET_ANGLES = [12, 18, 26, 36, 50];

export function buildColorPicker(store: SceneStore, renderer: PreviewRenderer): HTMLElement {
  const panel = document.createElement('section');
  panel.className = 'panel color-panel';
  panel.innerHTML = '<h2>调色选择器</h2>';
  const body = document.createElement('div');
  body.className = 'color-body';
  body.innerHTML = `
    <p class="color-hint" data-role="hint">先在预览区选择一个已布灯灯位</p>
    <label class="color-row">色温
      <input type="range" min="2200" max="9000" step="100" value="5600" data-role="temp" disabled />
      <output data-role="temp-out">5600K</output>
    </label>
    <div class="preset-row" data-role="temp-presets"></div>
    <label class="color-row">光束角
      <input type="range" min="6" max="60" step="2" value="26" data-role="angle" disabled />
      <output data-role="angle-out">26°</output>
    </label>
    <div class="preset-row" data-role="angle-presets"></div>
    <div class="swatch" data-role="swatch"></div>`;
  panel.appendChild(body);

  const hint = body.querySelector('[data-role="hint"]') as HTMLElement;
  const tempInput = body.querySelector('[data-role="temp"]') as HTMLInputElement;
  const tempOut = body.querySelector('[data-role="temp-out"]') as HTMLElement;
  const angleInput = body.querySelector('[data-role="angle"]') as HTMLInputElement;
  const angleOut = body.querySelector('[data-role="angle-out"]') as HTMLElement;
  const swatch = body.querySelector('[data-role="swatch"]') as HTMLElement;
  const tempPresets = body.querySelector('[data-role="temp-presets"]') as HTMLElement;
  const anglePresets = body.querySelector('[data-role="angle-presets"]') as HTMLElement;

  const applyTemp = (kelvin: number): void => {
    const positionId = store.selectedPositionId;
    if (positionId === null) return;
    const start = performance.now();
    const ok = store.updateColorTemp(positionId, kelvin);
    if (ok) {
      renderer.updateEntry(`${store.currentCueId}#${positionId}`);
      metrics.recordColor(performance.now() - start);
      tempOut.textContent = `${kelvin}K`;
      swatch.style.background = colorTempToCss(kelvin);
    }
  };

  const applyAngle = (angle: number): void => {
    const positionId = store.selectedPositionId;
    if (positionId === null) return;
    if (store.updateBeamAngle(positionId, angle)) {
      renderer.updateEntry(`${store.currentCueId}#${positionId}`);
      angleOut.textContent = `${angle}°`;
    }
  };

  for (const kelvin of PRESET_TEMPS) {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'preset-chip';
    button.textContent = `${kelvin}K`;
    button.style.setProperty('--chip-color', colorTempToCss(kelvin));
    button.addEventListener('click', () => applyTemp(kelvin));
    tempPresets.appendChild(button);
  }
  for (const angle of PRESET_ANGLES) {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'preset-chip';
    button.textContent = `${angle}°`;
    button.addEventListener('click', () => applyAngle(angle));
    anglePresets.appendChild(button);
  }

  tempInput.addEventListener('input', () => applyTemp(Number(tempInput.value)));
  angleInput.addEventListener('input', () => applyAngle(Number(angleInput.value)));

  const refresh = (): void => {
    const positionId = store.selectedPositionId;
    const entry = positionId === null ? undefined : store.getEntryForCurrent(positionId);
    if (positionId === null || !entry) {
      hint.textContent = '先在预览区选择一个已布灯灯位';
      tempInput.disabled = true;
      angleInput.disabled = true;
      swatch.style.background = 'transparent';
      return;
    }
    hint.textContent = `当前编辑 P${positionId} · ${entry.fixtureId} · ${store.currentCueId}`;
    tempInput.disabled = false;
    angleInput.disabled = false;
    tempInput.value = String(entry.colorTemp);
    angleInput.value = String(entry.beamAngle);
    tempOut.textContent = `${entry.colorTemp}K`;
    angleOut.textContent = `${entry.beamAngle}°`;
    swatch.style.background = colorTempToCss(entry.colorTemp);
  };

  store.subscribe((event) => {
    if (event.type === 'selection' || event.type === 'entry' || event.type === 'cue') refresh();
  });
  refresh();
  return panel;
}
