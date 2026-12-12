export type Verdict = 'retain' | 'reject' | 'review' | 'internal';

export type VerdictCategory =
  | 'ok-clean'
  | 'ok-entity-repaired'
  | 'ok-attribute-repaired'
  | 'ok-structure-closed'
  | 'reject-illegal-host'
  | 'reject-internal-address'
  | 'reject-unsafe-markup'
  | 'review-unclosed-structure'
  | 'review-unknown-namespace'
  | 'review-ambiguous-entity'
  | 'internal-prep-section';

export interface IllustrationEntry {
  file: string;
  sourceHost: string;
  allowed: boolean;
}

export interface IllustrationManifest {
  publicHosts: string[];
  internalHosts: string[];
  illustrations: IllustrationEntry[];
}

export interface ReleaseScope {
  publicHosts: string[];
  internalHosts: string[];
  prepSectionMarker: string;
}

export interface RawFragment {
  id: string;
  activityId: string;
  index: number;
  html: string;
  prep?: boolean;
}

export interface Activity {
  id: string;
  name: string;
}

export interface SemanticFeature {
  kind: 'svg' | 'math';
  ok: boolean;
  detail?: string;
}

export interface FragmentVerdict {
  fragmentId: string;
  activityId: string;
  index: number;
  verdict: Verdict;
  category: VerdictCategory;
  reason: string;
  prep?: boolean;
  placeholder?: string;
  features: SemanticFeature[];
}

export interface PipelineResult {
  fragment: RawFragment;
  verdict: FragmentVerdict;
  safeHtml: string;
  publicVisible: boolean;
}

export interface Dataset {
  generatedAt: string;
  scale: number;
  activities: Activity[];
  fragments: RawFragment[];
  manifest: IllustrationManifest;
  scope: ReleaseScope;
}
