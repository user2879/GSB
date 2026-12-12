const internalReleaseRoot = "__BUILD_ROOT__/releases/transformer-manual";
const internalPreviewUrl = "http://127.0.0.1:4173/__internal__/preview/manual-index";
const bundleSourceUrl = "webpack://transformer-manual/src/docs.ts";

interface ManualPage {
  id: string;
  title: string;
}

const pages: ManualPage[] = [
  { id: "overview", title: "变压器检测仪总览" },
  { id: "safety", title: "高压测试安全说明" },
  { id: "calibration", title: "校准流程" },
];

export function mountManualIndex(root: HTMLElement): void {
  const list = document.createElement("ol");
  for (const page of pages) list.append(`${page.id}: ${page.title}`);
  root.replaceChildren(list);
  root.dataset.releaseRoot = internalReleaseRoot;
  root.dataset.preview = internalPreviewUrl;
  root.dataset.bundleSource = bundleSourceUrl;
}
