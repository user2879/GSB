export type FragmentStatus = 'published' | 'rejected';

export type RejectCode =
  | 'script'
  | 'event-handler'
  | 'unsafe-embed'
  | 'external-host'
  | 'outside-navigation'
  | 'unsafe-style'
  | 'invalid-url'
  | 'invalid-markup'
  | 'declaration-mismatch';

export interface RawFragment {
  id: string;
  order: number;
  branchId: string;
  branchName: string;
  html: string;
}

export interface RawCorpus {
  version?: number;
  fragments: RawFragment[];
}

export interface HostAllowlist {
  hosts: string[];
}

export interface DeclaredAttachment {
  id: string;
  target: string;
  displayName?: string;
}

export interface FragmentDeclaration {
  id: string;
  expectedStatus?: FragmentStatus;
  visibleText?: string;
  caption?: string;
  voices?: string[];
  attachments?: DeclaredAttachment[];
  linkTexts?: string[];
  attachmentNames?: string[];
  inlineStructureCount?: number;
  voiceMarkerCount?: number;
}

export interface DeclarationsFile {
  version?: number;
  fragments: FragmentDeclaration[];
}

export interface ResolvedAttachment {
  id: string;
  declaredTarget: string;
  targetKey: string;
  resolvedHref: string;
  displayName: string;
  kind: 'link' | 'audio';
}

export interface SanitizeOptions {
  baseHref: string;
  allowedHosts: readonly string[];
  fragmentId: string;
  portable: boolean;
  namespaceIds: boolean;
}

export interface SanitizeResult {
  accepted: boolean;
  code?: RejectCode;
  detail?: string;
  html: string;
  visibleText: string;
  caption: string;
  voices: string[];
  attachments: ResolvedAttachment[];
  linkTexts: string[];
  attachmentNames: string[];
  inlineStructureCount: number;
  voiceMarkerCount: number;
  remarks: string[];
}

export interface PublicAttachment {
  id: string;
  declaredTarget: string;
  targetKey: string;
  resolvedTarget: string;
  displayName: string;
  kind: 'link' | 'audio';
}

export interface ScorebookItem {
  id: string;
  order: number;
  branchId: string;
  branchName: string;
  status: FragmentStatus;
  voices: string[];
  caption: string;
  visibleText: string;
  html: string;
  attachments: PublicAttachment[];
  linkTexts: string[];
  attachmentNames: string[];
  sourceBytes: number;
  rejection?: {
    code: RejectCode;
    label: string;
  };
  audit?: {
    declaredVisibleText?: string;
    visibleTextMatches?: boolean;
    attachmentTargetsMatch?: boolean;
    expectedAttachments?: DeclaredAttachment[];
    inlineStructureCount?: number;
    voiceMarkerCount?: number;
  };
}

export interface Scorebook {
  version: 1;
  allowlist: string[];
  summary: {
    total: number;
    published: number;
    rejected: number;
    visibleTextAgreement: number;
    attachmentMismatches: number;
    captionVoiceAttachmentRetention: number;
  };
  items: ScorebookItem[];
}

export interface FilterState {
  branchId: string;
  voice: string;
  keyword: string;
  fragmentId: string;
}

export interface RenderMetrics {
  totalItems: number;
  publishedItems: number;
  rejectedItems: number;
  renderStartedAt: number;
  renderFinishedAt: number;
  renderTotalMs: number;
  p95ItemMs: number;
  maxItemMs: number;
  cls: number;
  jsCssBytes: number;
  scriptExecutionSignals: number;
  cspViolations: number;
  blockedUrlAttempts: number;
  resourceRequests: number;
  offAllowlistRequests: number;
}
