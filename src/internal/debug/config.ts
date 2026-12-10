/**
 * 内部联调配置（仅用于本机 debug.html 调试入口）。
 * 公开构建（vite.config.public.ts，入口仅 index.html）不得引用本模块；
 * scripts/audit-release.mjs 会扫描 dist，确认下列内部签名 0 暴露。
 */
export const INTERNAL_DEBUG_CONFIG = {
  debugPanel: true,
  debugDataPath: '/internal-debug/annotations-debug.json',
  debugPanelScript: '/internal-debug/debug-panel.js',
  internalHosts: [
    'https://map-debug.internal.survey.local',
    'http://10.20.30.40:8080',
    'wss://debug-gateway.internal.survey.local:9100',
  ],
  internalApiEntries: [
    '/api/internal/debug/events',
    '/api/internal/debug/annotations',
  ],
  debugMarker: '__GSB_INTERNAL_DEBUG__',
} as const;

export type InternalDebugConfig = typeof INTERNAL_DEBUG_CONFIG;
