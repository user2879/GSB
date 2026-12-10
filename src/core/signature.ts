import type { AttributeEntry, DomSignature, IRNode } from './types.js';

function pathFor(parentPath: string, tag: string, siblings: Map<string, number>): string {
  const index = siblings.get(tag) ?? 0;
  siblings.set(tag, index + 1);
  return `${parentPath}/${tag}[${index}]`;
}

export function signatureFromDom(root: Node): DomSignature {
  const textNodes: string[] = [];
  const attributes: AttributeEntry[] = [];
  const counts: DomSignature['counts'] = {
    elements: 0,
    lists: 0,
    listItems: 0,
    tables: 0,
    tableCells: 0,
    emphasis: 0,
  };
  const emphasis = new Set(['b', 'cite', 'code', 'del', 'dfn', 'em', 'i', 'ins', 'kbd', 'mark', 'q', 's', 'samp', 'small', 'strong', 'sub', 'sup', 'u', 'var']);

  const visit = (node: Node, parentPath: string, siblings: Map<string, number>): void => {
    if (node.nodeType === Node.TEXT_NODE) {
      textNodes.push((node as Text).data);
      return;
    }
    if (node.nodeType !== Node.ELEMENT_NODE) return;
    const element = node as Element;
    const tag = element.localName.toLowerCase();
    const path = pathFor(parentPath, tag, siblings);
    counts.elements += 1;
    if (tag === 'ul' || tag === 'ol') counts.lists += 1;
    else if (tag === 'li') counts.listItems += 1;
    else if (tag === 'table') counts.tables += 1;
    else if (tag === 'td' || tag === 'th') counts.tableCells += 1;
    else if (emphasis.has(tag)) counts.emphasis += 1;
    for (const attribute of Array.from(element.attributes)) {
      attributes.push({ tag, path, name: attribute.name, value: attribute.value });
    }
    const childSiblings = new Map<string, number>();
    for (const child of Array.from(element.childNodes)) visit(child, path, childSiblings);
  };

  const rootSiblings = new Map<string, number>();
  for (const child of Array.from(root.childNodes)) visit(child, '', rootSiblings);
  return { textNodes, attributes, counts };
}

export function signatureFromIR(nodes: readonly IRNode[]): DomSignature {
  const textNodes: string[] = [];
  const attributes: AttributeEntry[] = [];
  const counts: DomSignature['counts'] = {
    elements: 0,
    lists: 0,
    listItems: 0,
    tables: 0,
    tableCells: 0,
    emphasis: 0,
  };
  const emphasis = new Set(['b', 'cite', 'code', 'del', 'dfn', 'em', 'i', 'ins', 'kbd', 'mark', 'q', 's', 'samp', 'small', 'strong', 'sub', 'sup', 'u', 'var']);

  const visit = (node: IRNode, parentPath: string, siblings: Map<string, number>): void => {
    if (node.kind === 'text') {
      textNodes.push(node.value);
      return;
    }
    const path = pathFor(parentPath, node.tag, siblings);
    counts.elements += 1;
    if (node.tag === 'ul' || node.tag === 'ol') counts.lists += 1;
    else if (node.tag === 'li') counts.listItems += 1;
    else if (node.tag === 'table') counts.tables += 1;
    else if (node.tag === 'td' || node.tag === 'th') counts.tableCells += 1;
    else if (emphasis.has(node.tag)) counts.emphasis += 1;
    for (const [name, value] of node.attrs) attributes.push({ tag: node.tag, path, name, value });
    const childSiblings = new Map<string, number>();
    for (const child of node.children) visit(child, path, childSiblings);
  };

  const roots = new Map<string, number>();
  for (const node of nodes) visit(node, '', roots);
  return { textNodes, attributes, counts };
}
