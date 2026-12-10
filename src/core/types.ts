export type IRNode = IRText | IRElement;

export interface IRText {
  kind: 'text';
  value: string;
}

export interface IRElement {
  kind: 'element';
  tag: string;
  attrs: ReadonlyArray<readonly [string, string]>;
  children: IRNode[];
}

export interface HostAllowlist {
  imageHosts: readonly string[];
  linkHosts: readonly string[];
  sameOriginImagePrefixes?: readonly string[];
}

export interface SanitizeOptions {
  allowlist: HostAllowlist;
  baseUrl?: string;
  maxOutputLength?: number;
  maxPlaceholderDepth?: number;
}

export interface SanitizeStats {
  textNodes: number;
  elements: number;
  attributes: number;
  lists: number;
  listItems: number;
  tables: number;
  tableCells: number;
  emphasis: number;
  removedElements: number;
  removedAttributes: number;
  removedUrls: number;
}

export interface SanitizeResult {
  nodes: IRNode[];
  stats: SanitizeStats;
  expandedLength: number;
}

export interface AttributeEntry {
  tag: string;
  path: string;
  name: string;
  value: string;
}

export interface DomSignature {
  textNodes: string[];
  attributes: AttributeEntry[];
  counts: {
    elements: number;
    lists: number;
    listItems: number;
    tables: number;
    tableCells: number;
    emphasis: number;
  };
}

export type UrlKind = 'image' | 'link';

export interface UrlDecision {
  allowed: boolean;
  value?: string;
  reason: string;
  host?: string;
}
