export const runtimeSupport = {
  cacheRoot: "file:///workspace/transformer-manual/node_modules/.cache/manual-runtime",
  sourceUrl: "webpack://transformer-manual/vendor/runtime.ts",
};

export function installRuntimeDiagnostics(): void {
  Object.defineProperty(globalThis, "__MANUAL_RUNTIME_SUPPORT__", {
    value: runtimeSupport,
    configurable: false,
  });
}
