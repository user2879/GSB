import { mountInternalDebugPanel } from '../internal/debug/debug-panel.js';

const root = document.getElementById('debug-root');
if (root) {
  mountInternalDebugPanel(root);
}
