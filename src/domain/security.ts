export type SourceStatus = 'valid' | 'missing' | 'invalid';

export interface HostRegistryEntry {
  host: string;
  institutionId: string;
  institutionName: string;
  schemes?: string[];
  sourcePathPrefixes?: string[];
}

export interface HostRegistry {
  schemaVersion: string;
  updatedAt: string;
  hosts: HostRegistryEntry[];
}

export interface SourceDeclarationInput {
  field: string;
  value: string;
}

export interface SourceLinkInput {
  raw: string | null;
  declaredBy?: string;
  duplicateDeclaration?: boolean;
  declarations?: SourceDeclarationInput[];
}

export interface SourceDecision {
  status: SourceStatus;
  reasonCodes: string[];
  raw: string | null;
  href: string | null;
  host: string | null;
  registryEntry: HostRegistryEntry | null;
  duplicateDeclaration: boolean;
  safeForNavigation: boolean;
}

export type PreviewDecision = 'absent' | 'allowed' | 'restricted';

export interface PreviewPermissionMatrix {
  renderingMode: 'sanitized-structured-blocks';
  scriptExecution: 'denied-by-construction';
  formSubmission: 'denied-by-construction';
  parentDocumentWrite: 'denied-by-construction';
  topLevelNavigation: 'denied-by-construction';
  popupWindow: 'denied-by-construction';
  iframeEmbedding: 'not-used';
  externalResourceRequest: 'denied-only-approved-local-assets';
  untrustedHtmlReachability: 'build-time-removed';
}

export interface PreviewBlock {
  id: string;
  type: 'heading' | 'paragraph' | 'list' | 'figure';
  text?: string;
  items?: string[];
  src?: string;
  alt?: string;
  caption?: string;
  resourceId?: string;
}

export interface PreviewEvidence {
  scriptTags: number;
  formTags: number;
  eventAttributes: number;
  javascriptProtocols: number;
  popupCalls: number;
  parentWrites: number;
  topNavigationCalls: number;
  dangerousSignalTotal: number;
  safeBlockCount: number;
}

export interface RawPreviewDocument {
  documentId: string;
  scopeClassification: 'public' | 'internal' | string;
  kind?: string;
  title: string;
  html: string;
  internalAddress?: string;
  resourceIds?: string[];
  expectedDecision?: PreviewDecision;
  expectedReasonCodes?: string[];
  containsFormOrScript?: boolean;
}

export interface ScopeResource {
  id: string;
  kind: string;
  declaredClassification: 'public' | 'internal' | 'debug' | string;
  publicPath?: string;
  sourcePath?: string;
  bytes?: number;
  sha256?: string;
  address?: string;
}

export interface PreviewScopeDeclaration {
  schemaVersion?: string;
  declarationName?: string;
  declaredAt?: string;
  publicPathPrefixes?: string[];
  forbiddenPathFragments?: string[];
  forbiddenContentMarkers?: string[];
  resources: ScopeResource[];
}

export interface PreviewDecisionResult {
  documentId: string | null;
  decision: PreviewDecision;
  reasonCodes: string[];
  title: string | null;
  blocks: PreviewBlock[];
  resourceIds: string[];
  permissions: PreviewPermissionMatrix;
  evidence: PreviewEvidence;
  publicVisible: boolean;
}

const ENTITY_PATTERN = /&(?:#\d+|#x[0-9a-fA-F]+|[A-Za-z][A-Za-z0-9-]*);/;
const PERMISSIONS: PreviewPermissionMatrix = {
  renderingMode: 'sanitized-structured-blocks',
  scriptExecution: 'denied-by-construction',
  formSubmission: 'denied-by-construction',
  parentDocumentWrite: 'denied-by-construction',
  topLevelNavigation: 'denied-by-construction',
  popupWindow: 'denied-by-construction',
  iframeEmbedding: 'not-used',
  externalResourceRequest: 'denied-only-approved-local-assets',
  untrustedHtmlReachability: 'build-time-removed'
};

function invalidSource(
  raw: string | null,
  reasonCode: string,
 duplicateDeclaration = false
): SourceDecision {
  return {
    status: 'invalid',
    reasonCodes: [reasonCode],
    raw,
    href: null,
    host: null,
    registryEntry: null,
    duplicateDeclaration,
    safeForNavigation: false
  };
}

export function normalizeSourceLink(
  input: SourceLinkInput | null | undefined,
  registry: HostRegistry
): SourceDecision {
  const raw = typeof input?.raw === 'string' ? input.raw : null;
  if (raw === null || raw.trim().length === 0) {
    return {
      status: 'missing',
      reasonCodes: ['source-absent'],
      raw,
      href: null,
      host: null,
      registryEntry: null,
      duplicateDeclaration: false,
      safeForNavigation: false
    };
  }

  const declarations = input?.declarations ?? [];
  const duplicateDeclaration = input?.duplicateDeclaration === true || declarations.length > 1;
  if (duplicateDeclaration) {
    return invalidSource(raw, 'duplicate-declaration', true);
  }
  if (/^\s|\s$/.test(raw) || /[\u0000-\u001f\u007f]/.test(raw)) {
    return invalidSource(raw, 'unsafe-whitespace-or-control-character');
  }
  if (ENTITY_PATTERN.test(raw)) {
    return invalidSource(raw, 'character-entity-encoding');
  }
  if (raw.startsWith('//')) {
    return invalidSource(raw, 'protocol-relative-url');
  }

  const protocolMatch = /^([A-Za-z][A-Za-z0-9+.-]*):\/\//.exec(raw);
  if (protocolMatch && protocolMatch[1].toLowerCase() !== 'https') {
    return invalidSource(raw, 'non-https-protocol');
  }
  if (/^https:\/\//i.test(raw)) {
    const schemeAndPrefix = raw.slice(0, raw.indexOf('//') + 2);
    const authority = raw.slice(raw.indexOf('//') + 2).split(/[/?#]/)[0] ?? '';
    if (/[A-Z]/.test(schemeAndPrefix) || /[A-Z]/.test(authority)) {
      return invalidSource(raw, 'case-mutated-declaration');
    }
  }
  if (!/^https:\/\/[a-z0-9](?:[a-z0-9-]*[a-z0-9])?(?:\.[a-z0-9](?:[a-z0-9-]*[a-z0-9])?)+(?::\d+)?(?:[/?#].*)?$/.test(raw)) {
    return invalidSource(raw, 'malformed-url');
  }
  if (raw.includes('@')) {
    return invalidSource(raw, 'userinfo-not-allowed');
  }

  let parsed: URL;
  try {
    parsed = new URL(raw);
  } catch {
    return invalidSource(raw, 'malformed-url');
  }
  if (parsed.protocol !== 'https:') {
    return invalidSource(raw, 'non-https-protocol');
  }

  const host = parsed.hostname.toLowerCase();
  const registryEntry = registry.hosts.find((entry) => entry.host.toLowerCase() === host) ?? null;
  if (!registryEntry) {
    return invalidSource(raw, 'host-not-registered');
  }
  const allowedSchemes = registryEntry.schemes ?? ['https'];
  if (!allowedSchemes.includes('https')) {
    return invalidSource(raw, 'scheme-not-in-registry');
  }

  return {
    status: 'valid',
    reasonCodes: ['registered-host'],
    raw,
    href: raw,
    host,
    registryEntry,
    duplicateDeclaration: false,
    safeForNavigation: true
  };
}

function decodeHtmlEntities(value: string): string {
  const named: Record<string, string> = {
    amp: '&',
    lt: '<',
    gt: '>',
    quot: '"',
    apos: "'",
    nbsp: ' ',
    copy: '©',
    hellip: '…'
  };
  return value.replace(/&(#\d+|#x[0-9a-fA-F]+|[A-Za-z][A-Za-z0-9]+);/g, (entity, body) => {
    if (body.startsWith('#x') || body.startsWith('#X')) {
      return String.fromCodePoint(Number.parseInt(body.slice(2), 16));
    }
    if (body.startsWith('#')) {
      return String.fromCodePoint(Number.parseInt(body.slice(1), 10));
    }
    return named[body] ?? entity;
  });
}

function collapseText(value: string): string {
  return decodeHtmlEntities(value)
    .replace(/<[^>]*>/g, '')
    .replace(/\s+/g, ' ')
    .trim();
}

function parseAttributes(tag: string): Record<string, string> {
  const attributes: Record<string, string> = {};
  const pattern = /([a-zA-Z_:][-a-zA-Z0-9_:.]*)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?/g;
  let match: RegExpExecArray | null;
  while ((match = pattern.exec(tag)) !== null) {
    attributes[match[1].toLowerCase()] = match[2] ?? match[3] ?? match[4] ?? '';
  }
  return attributes;
}

function countPattern(text: string, pattern: RegExp): number {
  return Array.from(text.matchAll(pattern)).length;
}

function emptyEvidence(safeBlockCount = 0): PreviewEvidence {
  return {
    scriptTags: 0,
    formTags: 0,
    eventAttributes: 0,
    javascriptProtocols: 0,
    popupCalls: 0,
    parentWrites: 0,
    topNavigationCalls: 0,
    dangerousSignalTotal: 0,
    safeBlockCount
  };
}

function evaluatePublicHtml(
  preview: RawPreviewDocument,
  scope: PreviewScopeDeclaration
): PreviewDecisionResult {
  const publicPaths = new Set(
    scope.resources
      .filter((resource) => resource.declaredClassification === 'public' && typeof resource.publicPath === 'string')
      .map((resource) => resource.publicPath as string)
  );
  const publicResourceIds = new Set(
    scope.resources.filter((resource) => resource.declaredClassification === 'public').map((resource) => resource.id)
  );

  const evidence: PreviewEvidence = {
    scriptTags: countPattern(preview.html, /<script\b/gi),
    formTags: countPattern(preview.html, /<form\b/gi),
    eventAttributes: countPattern(preview.html, /\son[a-z]+\s*=/gi),
    javascriptProtocols: countPattern(preview.html, /javascript:/gi),
    popupCalls: countPattern(preview.html, /window\.open\b/gi),
    parentWrites: countPattern(preview.html, /window\.parent|parent\.document|document\.write/gi),
    topNavigationCalls: countPattern(preview.html, /window\.top|top\.location|window\.location\s*=/gi),
    dangerousSignalTotal: 0,
    safeBlockCount: 0
  };
  evidence.dangerousSignalTotal = [
    evidence.scriptTags,
    evidence.formTags,
    evidence.eventAttributes,
    evidence.javascriptProtocols,
    evidence.popupCalls,
    evidence.parentWrites,
    evidence.topNavigationCalls
  ].reduce((sum, value) => sum + value, 0);

  const blocks: PreviewBlock[] = [];
  const usedResourceIds = new Set<string>();
  let blockSerial = 0;
  const nextId = (prefix: string) => `block-${prefix}-${(blockSerial += 1)}`;

  let listItems: string[] = [];
  const flushList = () => {
    if (listItems.length > 0) {
      blocks.push({ id: nextId('list'), type: 'list', items: listItems });
      listItems = [];
    }
  };

  const tokenPattern = /<figure\b[^>]*>[\s\S]*?<\/figure>|<(h[1-4]|p|li)\b[^>]*>([\s\S]*?)<\/\1>/gi;
  for (const match of preview.html.matchAll(tokenPattern)) {
    const token = match[0];
    if (token.startsWith('<figure')) {
      flushList();
      const inner = token;
      const imageMatch = /<img\b([^>]*)>/i.exec(inner);
      const captionMatch = /<figcaption\b[^>]*>([\s\S]*?)<\/figcaption>/i.exec(inner);
      const attributes = imageMatch ? parseAttributes(imageMatch[1] ?? '') : {};
      const src = attributes.src ?? '';
      const resourceId = (preview.resourceIds ?? []).find((id) => publicResourceIds.has(id)) ?? null;
      if (src && publicPaths.has(src)) {
        if (resourceId) usedResourceIds.add(resourceId);
        blocks.push({
          id: nextId('figure'),
          type: 'figure',
          src,
          alt: collapseText(attributes.alt ?? preview.title),
          caption: captionMatch ? collapseText(captionMatch[1]) : undefined,
          resourceId: resourceId ?? undefined
        });
      }
      continue;
    }

    const tag = (match[1] ?? 'p').toLowerCase();
    const text = collapseText(match[2] ?? '');
    if (!text) continue;
    if (tag === 'li') {
      listItems.push(text);
      continue;
    }
    flushList();
    if (tag.startsWith('h')) {
      blocks.push({ id: nextId('heading'), type: 'heading', text });
    } else {
      blocks.push({ id: nextId('paragraph'), type: 'paragraph', text });
    }
  }
  flushList();

  evidence.safeBlockCount = blocks.length;
  const reasonCodes = ['public-safe-content'];
  if (evidence.dangerousSignalTotal > 0) reasonCodes.push('untrusted-markup-neutralized');
  if (blocks.length === 0) {
    return {
      documentId: preview.documentId,
      decision: 'restricted',
      reasonCodes: ['no-public-safe-content'],
      title: preview.title,
      blocks: [],
      resourceIds: [...usedResourceIds],
      permissions: PERMISSIONS,
      evidence,
      publicVisible: false
    };
  }

  return {
    documentId: preview.documentId,
    decision: 'allowed',
    reasonCodes,
    title: preview.title,
    blocks,
    resourceIds: [...usedResourceIds],
    permissions: PERMISSIONS,
    evidence,
    publicVisible: true
  };
}

export function evaluatePreviewDocument(
  preview: RawPreviewDocument | null | undefined,
  scope: PreviewScopeDeclaration
): PreviewDecisionResult {
  if (!preview) {
    return {
      documentId: null,
      decision: 'absent',
      reasonCodes: ['preview-document-absent'],
      title: null,
      blocks: [],
      resourceIds: [],
      permissions: PERMISSIONS,
      evidence: emptyEvidence(),
      publicVisible: false
    };
  }

  const internalResourceIds = new Set(
    scope.resources
      .filter((resource) => resource.declaredClassification === 'internal' || resource.declaredClassification === 'debug')
      .map((resource) => resource.id)
  );
  const referencesInternalResource = (preview.resourceIds ?? []).some((id) => internalResourceIds.has(id));
  const declaresInternalScope = preview.scopeClassification === 'internal';
  const hasInternalAddress = typeof preview.internalAddress === 'string' && preview.internalAddress.length > 0;

  if (declaresInternalScope || referencesInternalResource || hasInternalAddress) {
    const reasonCodes = ['internal-scope'];
    if (referencesInternalResource) reasonCodes.push('internal-resource-reference');
    if (hasInternalAddress) reasonCodes.push('internal-preview-address');
    return {
      documentId: preview.documentId,
      decision: 'restricted',
      reasonCodes,
      title: preview.title,
      blocks: [],
      resourceIds: [],
      permissions: PERMISSIONS,
      evidence: {
        ...emptyEvidence(),
        scriptTags: countPattern(preview.html, /<script\b/gi),
        formTags: countPattern(preview.html, /<form\b/gi),
        eventAttributes: countPattern(preview.html, /\son[a-z]+\s*=/gi)
      },
      publicVisible: false
    };
  }

  return evaluatePublicHtml(preview, scope);
}

export const PREVIEW_PERMISSION_MATRIX = PERMISSIONS;
