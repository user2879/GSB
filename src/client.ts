export interface DevicePageContext {
  deviceId: string;
  model: string;
  publicConfigHref: string;
  previewHref: string | null;
}

declare global {
  interface Window {
    __DEVICE_CONTROL__?: Readonly<DevicePageContext> & {
      enhanced: boolean;
      enhancedAt: string;
    };
  }
}

const page = document.querySelector<HTMLElement>("[data-device-page]");

if (page) {
  const context: DevicePageContext = {
    deviceId: page.dataset.deviceId ?? "",
    model: page.dataset.model ?? "",
    publicConfigHref:
      page.dataset.publicConfigHref ?? "/configuration.html#calibration",
    previewHref: page.dataset.previewHref || null,
  };

  const markCurrentNavigation = (): void => {
    const here = window.location.pathname;
    for (const link of document.querySelectorAll<HTMLAnchorElement>(
      "[data-site-nav] a[href]",
    )) {
      const url = new URL(link.href, window.location.href);
      const isCurrent = url.pathname === here;
      link.toggleAttribute("aria-current", isCurrent);
      if (isCurrent) {
        link.setAttribute("aria-current", "page");
      }
    }
  };

  const markEnhanced = (): void => {
    const enhancedAt = new Date().toISOString();
    document.documentElement.dataset.enhanced = "true";
    page.dataset.enhanced = "true";
    window.__DEVICE_CONTROL__ = Object.freeze({
      ...context,
      enhanced: true,
      enhancedAt,
    });
  };

  markCurrentNavigation();
  markEnhanced();

  document.addEventListener("click", (event) => {
    const target = event.target as Element | null;
    if (target?.closest("a[href^='#'], a[data-print-link]")) {
      document.documentElement.dataset.navigationIntent = "true";
    }
  });
}

export {};
