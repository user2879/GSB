import type { PreviewDecisionResult, SourceDecision } from './security';

export interface InstitutionRef {
  institutionId: string;
  institutionName: string;
  submissionDesk?: string;
}

export interface CaveRef {
  code: string;
  name: string;
  region: string;
}

export interface NicheRef {
  code: string;
  label: string;
  wall: string;
}

export interface BodyOwnership {
  ownerId: string;
  ownerName: string;
  custodian: string;
  transcriptionStatus: string;
}

export interface SourceOwnership {
  declaredByInstitutionId: string;
  registryHost: string | null;
  normalizedHost: string | null;
  registryInstitutionId: string | null;
  registryInstitutionName: string | null;
}

export interface InscriptionRecord {
  id: string;
  sequence: number;
  batchId: string;
  receivedAt: string;
  submissionInstitution: InstitutionRef;
  cave: CaveRef;
  niche: NicheRef;
  body: string;
  bodyOwnership: BodyOwnership;
  source: SourceDecision;
  sourceOwnership: SourceOwnership;
  preview: PreviewDecisionResult;
  contextNote: string;
}

export interface CorpusDataset {
  schemaVersion: string;
  generatedAt: string;
  count: number;
  records: InscriptionRecord[];
}

export interface ReleaseScope {
  schemaVersion: string;
  declarationName: string;
  declaredAt: string;
  policy: Record<string, string>;
  publicResourceCount: number;
  publicResources: Array<{
    id: string;
    publicPath: string;
    bytes: number;
    sha256: string | null;
  }>;
  restrictedResourceCount: number;
}

export interface HostRegistryPublic {
  schemaVersion: string;
  updatedAt: string;
  hosts: Array<{
    host: string;
    institutionId: string;
    institutionName: string;
    schemes: string[];
  }>;
}
