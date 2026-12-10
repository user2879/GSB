import type { IRNode } from './types.js';

/** Build real DOM nodes only from the sanitizer's inert IR. */
export function renderIR(nodes: readonly IRNode[], documentNode: Document): DocumentFragment {
  const fragment = documentNode.createDocumentFragment();
  appendIR(nodes, fragment, documentNode);
  return fragment;
}

export function appendIR(nodes: readonly IRNode[], parent: Node, documentNode: Document): void {
  for (const node of nodes) {
    if (node.kind === 'text') {
      parent.appendChild(documentNode.createTextNode(node.value));
      continue;
    }
    const element = documentNode.createElement(node.tag);
    for (const [name, value] of node.attrs) element.setAttribute(name, value);
    for (const child of node.children) {
      if (child.kind === 'text') element.appendChild(documentNode.createTextNode(child.value));
      else appendIR([child], element, documentNode);
    }
    parent.appendChild(element);
  }
}
