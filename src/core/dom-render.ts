import type { IRNode, SanitizeResult } from './types.js';
import { sanitizeComment } from './sanitize.js';

/**
 * IR -> 真实 DOM。所有文本经 createTextNode 注入，所有属性经 setAttribute
 * （浏览器会按属性规则处理，事件处理器永远不会被创建）。
 * 白名单图标才创建 <img> 并设置 src；占位图标只创建内联 SVG 占位盒。
 */

const SVG_NS = 'http://www.w3.org/2000/svg';

function createPlaceholderSvg(doc: Document): SVGSVGElement {
  const svg = doc.createElementNS(SVG_NS, 'svg');
  svg.setAttribute('viewBox', '0 0 24 24');
  svg.setAttribute('width', '18');
  svg.setAttribute('height', '18');
  svg.setAttribute('aria-hidden', 'true');
  const rect = doc.createElementNS(SVG_NS, 'rect');
  rect.setAttribute('x', '2');
  rect.setAttribute('y', '4');
  rect.setAttribute('width', '20');
  rect.setAttribute('height', '16');
  rect.setAttribute('rx', '2');
  rect.setAttribute('fill', 'none');
  rect.setAttribute('stroke', 'currentColor');
  rect.setAttribute('stroke-width', '1.6');
  const circle = doc.createElementNS(SVG_NS, 'circle');
  circle.setAttribute('cx', '8.5');
  circle.setAttribute('cy', '9.5');
  circle.setAttribute('r', '1.6');
  circle.setAttribute('fill', 'currentColor');
  const path = doc.createElementNS(SVG_NS, 'path');
  path.setAttribute('d', 'M4 17l4.5-4.5 3.5 3.5 3-3L20 17');
  path.setAttribute('fill', 'none');
  path.setAttribute('stroke', 'currentColor');
  path.setAttribute('stroke-width', '1.6');
  path.setAttribute('stroke-linecap', 'round');
  path.setAttribute('stroke-linejoin', 'round');
  svg.append(rect, circle, path);
  return svg;
}

export function irToDom(nodes: IRNode[], doc: Document): Node[] {
  const created: Node[] = [];
  for (const node of nodes) {
    if (node.kind === 'text') {
      created.push(doc.createTextNode(node.value));
      continue;
    }
    const element = doc.createElement(node.tag);
    for (const [name, value] of Object.entries(node.attrs)) {
      element.setAttribute(name, value);
    }
    if (node.tag === 'span' && node.attrs['data-icon-status'] === 'placeholder') {
      element.classList.add('gsb-icon-placeholder');
      element.setAttribute('role', 'img');
      element.setAttribute('aria-label', node.attrs['data-icon-alt']
        ? `图标占位：${node.attrs['data-icon-alt']}（外部主机不在白名单）`
        : '外部图标已按白名单策略占位');
      element.appendChild(createPlaceholderSvg(doc));
    } else if (node.tag === 'img') {
      element.classList.add('gsb-icon', 'gsb-icon-show');
      element.setAttribute('decoding', 'async');
      element.setAttribute('loading', 'eager');
      element.addEventListener('error', () => {
        // 网络/资源失败时退化为占位样式，仍不执行任何内容。
        element.classList.add('gsb-icon-broken');
      }, { once: true });
    } else if (node.tag === 'a') {
      element.setAttribute('rel', 'noopener noreferrer');
      element.setAttribute('target', '_blank');
    }
    for (const child of node.children) {
      const childNodes = irToDom([child], doc);
      for (const childNode of childNodes) element.appendChild(childNode);
    }
    created.push(element);
  }
  return created;
}

export interface MountedComment {
  result: SanitizeResult;
  content: HTMLElement;
  /** 纯渲染耗时（sanitize + DOM 构建），毫秒，由调用方用 performance.now 计时。 */
}

/** 将一条批注渲染进容器（替换旧内容），返回净化结果。 */
export function mountComment(
  source: string,
  whitelist: readonly string[],
  container: HTMLElement,
  doc: Document = container.ownerDocument ?? document,
): SanitizeResult {
  const result = sanitizeComment(source, whitelist);
  container.replaceChildren();
  const nodes = irToDom(result.nodes, doc);
  for (const node of nodes) container.appendChild(node);
  return result;
}

/** 构建一个脱离文档的批注内容容器（批量窗口计时与逐条审计使用）。 */
export function buildDetachedComment(
  source: string,
  whitelist: readonly string[],
  doc: Document = document,
): MountedComment {
  const content = doc.createElement('div');
  content.className = 'comment-content gsb-comment-content';
  const result = mountComment(source, whitelist, content, doc);
  return { result, content };
}
