import { createHash } from 'node:crypto';
import { copyFileSync, mkdirSync, readFileSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import {
  evaluatePreviewDocument,
  normalizeSourceLink,
  type HostRegistry,
  type PreviewScopeDeclaration,
  type SourceDecision,
  type PreviewDecisionResult
} from '../src/domain/security.ts';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const dataDir = resolve(root, 'data');
const publicDataDir = resolve(root, 'public', 'data');
mkdirSync(publicDataDir, { recursive: true });
mkdirSync(resolve(root, 'reports'), { recursive: true });

const registry = JSON.parse(readFileSync(resolve(dataDir, 'host-allowlist.json'), 'utf8')) as HostRegistry;
const scope = JSON.parse(readFileSync(resolve(dataDir, 'preview-scope.json'), 'utf8')) as PreviewScopeDeclaration;
const sourceText = readFileSync(resolve(dataDir, 'inscriptions.source.jsonl'), 'utf8').trim();
const rawRecords = sourceText.split('\n').map((line) => JSON.parse(line) as Record<string, any>);

interface PreparedRecord {
  id: string;
  sequence: number;
  batchId: string;
  receivedAt: string;
  submissionInstitution: Record<string, string>;
  cave: Record<string, string>;
  niche: Record<string, string>;
  body: string;
  bodyOwnership: Record<string, string>;
  source: SourceDecision;
  sourceOwnership: Record<string, string | null>;
  preview: PreviewDecisionResult;
  contextNote: string;
}

const mismatches: Array<{ id: string; field: string; expected: unknown; actual: unknown }> = [];
const records: PreparedRecord[] = [];
const sourceCounts: Record<string, number> = {};
const previewCounts: Record<string, number> = {};
const reasonCounts: Record<string, number> = {};

for (const raw of rawRecords) {
  const source = normalizeSourceLink(raw.source, registry);
  const preview = evaluatePreviewDocument(raw.preview, scope);
  sourceCounts[source.status] = (sourceCounts[source.status] ?? 0) + 1;
  previewCounts[preview.decision] = (previewCounts[preview.decision] ?? 0) + 1;
  for (const reason of [...source.reasonCodes, ...preview.reasonCodes]) {
    reasonCounts[reason] = (reasonCounts[reason] ?? 0) + 1;
  }

  if (raw.expected?.sourceStatus !== source.status) {
    mismatches.push({ id: raw.id, field: 'sourceStatus', expected: raw.expected.sourceStatus, actual: source.status });
  }
  for (const reason of raw.expected?.sourceReasonCodes ?? []) {
    if (!source.reasonCodes.includes(reason)) {
      mismatches.push({ id: raw.id, field: 'sourceReason', expected: reason, actual: source.reasonCodes });
    }
  }
  if (raw.expected?.previewDecision !== preview.decision) {
    mismatches.push({ id: raw.id, field: 'previewDecision', expected: raw.expected.previewDecision, actual: preview.decision });
  }
  for (const reason of raw.expected?.previewReasonCodes ?? []) {
    if (!preview.reasonCodes.includes(reason)) {
      mismatches.push({ id: raw.id, field: 'previewReason', expected: reason, actual: preview.reasonCodes });
    }
  }

  records.push({
    id: raw.id,
    sequence: raw.sequence,
    batchId: raw.batchId,
    receivedAt: raw.receivedAt,
    submissionInstitution: raw.submissionInstitution,
    cave: raw.cave,
    niche: raw.niche,
    body: typeof raw.body === 'string' ? raw.body : '',
    bodyOwnership: raw.bodyOwnership,
    source,
    sourceOwnership: {
      ...raw.sourceOwnership,
      normalizedHost: source.host,
      registryInstitutionId: source.registryEntry?.institutionId ?? null,
      registryInstitutionName: source.registryEntry?.institutionName ?? null
    },
    preview,
    contextNote: raw.contextNote
  });
}

const publicResources = scope.resources.filter((resource) => resource.declaredClassification === 'public');
const resourceChecks: Array<{ id: string; publicPath: string; exists: boolean; sha256Match: boolean; bytes: number }> = [];
for (const resource of publicResources) {
  if (!resource.publicPath || !('sourcePath' in resource)) continue;
  const sourcePath = resolve(root, resource.sourcePath as string);
  const targetPath = join(root, 'public', resource.publicPath);
  mkdirSync(dirname(targetPath), { recursive: true });
  copyFileSync(sourcePath, targetPath);
  const content = readFileSync(targetPath);
  const sha256 = createHash('sha256').update(content).digest('hex');
  resourceChecks.push({
    id: resource.id,
    publicPath: resource.publicPath,
    exists: true,
    sha256Match: sha256 === resource.sha256,
    bytes: content.length
  });
}

const hostRegistryPublic = {
  schemaVersion: registry.schemaVersion,
  updatedAt: registry.updatedAt,
  hosts: registry.hosts.map((host) => ({
    host: host.host,
    institutionId: host.institutionId,
    institutionName: host.institutionName,
    schemes: host.schemes ?? ['https']
  }))
};
writeFileSync(resolve(publicDataDir, 'host-allowlist.json'), `${JSON.stringify(hostRegistryPublic, null, 2)}\n`);

const releaseScopePublic = {
  schemaVersion: '1.0',
  declarationName: '石窟寺题记公开预览范围声明（公开摘要）',
  declaredAt: scope.declaredAt ?? new Date().toISOString().slice(0, 10),
  policy: {
    sourceLinks: 'strict-https-and-exact-registered-host',
    previews: 'build-time-allowlist-extraction-and-structured-rendering',
    sourceMaps: 'not-emitted',
    internalResources: 'excluded-from-public-bundle'
  },
  publicResourceCount: publicResources.length,
  publicResources: resourceChecks.map((check) => ({
    id: check.id,
    publicPath: check.publicPath,
    bytes: check.bytes,
    sha256: resourceChecks.find((item) => item.id === check.id) ? scope.resources.find((item) => item.id === check.id)?.sha256 : null
  })),
  restrictedResourceCount: scope.resources.filter((resource) => resource.declaredClassification !== 'public').length
};
writeFileSync(resolve(publicDataDir, 'release-scope.json'), `${JSON.stringify(releaseScopePublic, null, 2)}\n`);

const dataset = {
  schemaVersion: '1.0',
  generatedAt: new Date().toISOString(),
  count: records.length,
  records
};
writeFileSync(resolve(publicDataDir, 'inscriptions.json'), JSON.stringify(dataset), 'utf8');

const sourceBytes = readFileSync(resolve(dataDir, 'inscriptions.source.jsonl')).length;
const preparedBytes = readFileSync(resolve(publicDataDir, 'inscriptions.json')).length;
const boundaryCounts = {
  total: records.length,
  emptyBody: records.filter((record) => record.body.length === 0).length,
  oneLineBody: records.filter((record) => record.body.split('\n').filter(Boolean).length === 1).length,
  missingSource: sourceCounts.missing ?? 0,
  validSource: sourceCounts.valid ?? 0,
  invalidSource: sourceCounts.invalid ?? 0,
  sharedLinkRecords: records.filter((record) => record.source.href === 'https://dunhuang-archive.example.org/rubbings/shared/cave-inscription-catalog-v3.json' || record.source.href === 'https://yungang-research.example.cn/rubbings/shared/yuanguang-annotation-index-2024.json').length,
  absentPreview: previewCounts.absent ?? 0,
  allowedPreview: previewCounts.allowed ?? 0,
  restrictedPreview: previewCounts.restricted ?? 0,
  previewWithAttackSignals: records.filter((record) => record.preview.evidence.dangerousSignalTotal > 0).length
};

const report = {
  generatedAt: new Date().toISOString(),
  passed: mismatches.length === 0 && resourceChecks.every((check) => check.sha256Match),
  sourceBytes,
  preparedBytes,
  sourceCounts,
  previewCounts,
  reasonCounts,
  boundaryCounts,
  resourceChecks,
  mismatches
};
writeFileSync(resolve(root, 'reports', 'data-preparation.json'), `${JSON.stringify(report, null, 2)}\n`);

console.log(`Prepared ${records.length} records; source=${sourceCounts.valid ?? 0} valid/${sourceCounts.invalid ?? 0} invalid/${sourceCounts.missing ?? 0} missing`);
console.log(`Preview=${previewCounts.allowed ?? 0} allowed, ${previewCounts.restricted ?? 0} restricted, ${previewCounts.absent ?? 0} absent`);
if (mismatches.length > 0) {
  console.error(`Policy/ground-truth mismatches: ${mismatches.length}`);
  console.error(JSON.stringify(mismatches.slice(0, 20), null, 2));
  process.exit(1);
}
if (!resourceChecks.every((check) => check.sha256Match)) {
  console.error('Public resource hash verification failed');
  process.exit(1);
}
