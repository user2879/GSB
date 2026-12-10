import { INTERNAL_DEBUG_CONFIG } from './config.js';

/**
 * 内部调试面板：只被 src/debug/main.ts（debug.html 入口）加载。
 * 提供内部调试数据路径与联调接口的只读状态展示，不参与公开站点。
 */
export function mountInternalDebugPanel(container: HTMLElement): void {
  const panel = document.createElement('section');
  panel.className = 'internal-debug-panel';
  panel.dataset.debugMarker = INTERNAL_DEBUG_CONFIG.debugMarker;

  const heading = document.createElement('h2');
  heading.textContent = '内部调试面板（仅限本机联调入口）';
  panel.appendChild(heading);

  const list = document.createElement('ul');
  for (const path of [
    INTERNAL_DEBUG_CONFIG.debugDataPath,
    INTERNAL_DEBUG_CONFIG.debugPanelScript,
    ...INTERNAL_DEBUG_CONFIG.internalApiEntries,
    ...INTERNAL_DEBUG_CONFIG.internalHosts,
  ]) {
    const item = document.createElement('li');
    item.textContent = path;
    list.appendChild(item);
  }
  panel.appendChild(list);

  const note = document.createElement('p');
  note.textContent = '该入口与这些内部地址不得出现在公开构建产物中。';
  panel.appendChild(note);
  container.appendChild(panel);
}
