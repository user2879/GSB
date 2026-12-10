import type { HostAllowlist } from '../core/types.js';

export interface DashboardCondition {
  key: string;
  sourceId: string;
  location: string;
  gateId: string;
  gateName: string;
  opening: string;
  waterLevel: string;
  template: string;
  values: Readonly<Record<string, unknown>>;
  declaredEmpty: boolean;
  declaredSingleText: boolean;
  sourceOrder: number;
}

export interface DashboardDataset {
  schemaVersion: number;
  conditions: DashboardCondition[];
  allowlist: HostAllowlist;
}

type UnknownRecord = Record<string, unknown>;

const DEFAULT_TEMPLATE = [
  '<p><strong>开度</strong> {{opening}} m，<strong>水位</strong> {{waterLevel}} m。</p>',
  '<p class="operation-hint">{{note}}</p>',
].join('');

function asRecord(value: unknown): UnknownRecord | null {
  return value !== null && typeof value === 'object' && !Array.isArray(value)
    ? (value as UnknownRecord)
    : null;
}

function firstDefined(...values: unknown[]): unknown {
  for (const value of values) {
    if (value !== undefined && value !== null) return value;
  }
  return undefined;
}

function displayString(value: unknown, fallback = ''): string {
  if (value === undefined || value === null) return fallback;
  if (typeof value === 'string') return value;
  if (typeof value === 'number' || typeof value === 'boolean' || typeof value === 'bigint') {
    return String(value);
  }
  const record = asRecord(value);
  if (record) {
    const nested = firstDefined(record.value, record.text, record.label, record.name);
    if (nested !== undefined) return displayString(nested, fallback);
  }
  return fallback;
}

function rootEntries(root: unknown): unknown[] {
  if (Array.isArray(root)) return root;
  const record = asRecord(root);
  if (!record) return [];
  const candidate = firstDefined(
    record.entries,
    record.items,
    record.conditions,
    record.records,
    record.corpus,
    record.data,
  );
  if (Array.isArray(candidate)) return candidate;
  const dataRecord = asRecord(candidate);
  if (dataRecord) {
    const nested = firstDefined(dataRecord.entries, dataRecord.items, dataRecord.conditions);
    if (Array.isArray(nested)) return nested;
  }
  return [];
}

function normalizeValues(value: unknown): Record<string, unknown> {
  const record = asRecord(value);
  if (!record) return {};
  const result: Record<string, unknown> = {};
  for (const [key, entry] of Object.entries(record)) {
    if (key === '__proto__' || key === 'constructor' || key === 'prototype') continue;
    if (entry === undefined || entry === null) {
      result[key] = '';
    } else if (
      typeof entry === 'string' ||
      typeof entry === 'number' ||
      typeof entry === 'boolean' ||
      typeof entry === 'bigint'
    ) {
      result[key] = entry;
    } else if (Array.isArray(entry)) {
      result[key] = entry.map((item) => displayString(item)).join('');
    } else {
      const nested = asRecord(entry);
      result[key] = nested ? displayString(firstDefined(nested.value, nested.text, nested.label), '') : '';
    }
  }
  return result;
}

function templateFromItem(item: UnknownRecord): string {
  const direct = firstDefined(
    item.template,
    item.sourceTemplate,
    item.templateSource,
    item.markup,
    item.richText,
    item.html,
    item.body,
    item.content,
  );
  if (typeof direct === 'string') return direct;
  const templateRecord = asRecord(direct);
  if (templateRecord) {
    const nested = firstDefined(templateRecord.source, templateRecord.markup, templateRecord.html, templateRecord.body, templateRecord.content);
    if (typeof nested === 'string') return nested;
  }
  return DEFAULT_TEMPLATE;
}

function valuesFromItem(item: UnknownRecord): Record<string, unknown> {
  const candidate = firstDefined(item.values, item.placeholders, item.slots, item.bindings);
  return normalizeValues(candidate);
}

function normalizeCondition(raw: unknown, index: number): DashboardCondition | null {
  const item = asRecord(raw);
  if (!item) return null;
  const source = asRecord(item.source);
  const gate = asRecord(item.gate);
  const sourceMeta = asRecord(item.sourceMeta) ?? asRecord(item.meta);
  const metrics = asRecord(item.metrics);
  const fields = asRecord(item.fields);
  const explicitValues = valuesFromItem(item);

  const sourceId = displayString(
    firstDefined(
      item.sourceId,
      item.sourceNo,
      item.sourceNumber,
      item.sourceCode,
      source?.id,
      source?.number,
      source?.no,
      sourceMeta?.sourceId,
      sourceMeta?.number,
      item.reportId,
    ),
    `SRC-${String(index + 1).padStart(4, '0')}`,
  );
  const location = displayString(
    firstDefined(
      item.location,
      item.position,
      item.place,
      item.sourceLocation,
      source?.location,
      source?.position,
      source?.place,
      sourceMeta?.location,
      sourceMeta?.position,
    ),
    `第 ${index + 1} 条`,
  );
  const gateId = displayString(
    firstDefined(item.gateId, item.sluiceId, item.stationId, gate?.id, item.station),
    `GATE-${String((index % 24) + 1).padStart(2, '0')}`,
  );
  const gateName = displayString(
    firstDefined(item.gateName, item.sluiceName, item.title, gate?.name, item.name),
    `${gateId} 闸位`,
  );
  const opening = displayString(
    firstDefined(
      item.opening,
      item.openingValue,
      item.gateOpening,
      item.openDegree,
      metrics?.opening,
      fields?.opening,
      explicitValues.opening,
      explicitValues.open,
    ),
    '—',
  );
  const waterLevel = displayString(
    firstDefined(
      item.waterLevel,
      item.level,
      item.water,
      item.stage,
      metrics?.waterLevel,
      metrics?.level,
      fields?.waterLevel,
      fields?.level,
      explicitValues.waterLevel,
      explicitValues.level,
    ),
    '—',
  );
  const note = displayString(
    firstDefined(item.note, item.advice, item.operationHint, item.instruction, fields?.note, explicitValues.note),
    '按值班规程核对开度与水位后执行远端操作。',
  );
  const template = templateFromItem(item);
  const declaredEmpty = item.declaredEmpty === true || item.empty === true || template.length === 0;
  const declaredSingleText =
    item.declaredSingleText === true ||
    item.singleText === true ||
    (template.length > 0 && !template.includes('<') && !template.includes('&'));

  const values: Record<string, unknown> = {
    ...explicitValues,
    opening,
    open: opening,
    waterLevel,
    level: waterLevel,
    stage: waterLevel,
    sourceId,
    source_id: sourceId,
    sourceNo: sourceId,
    location,
    position: location,
    gateId,
    gateName,
    gate: gateName,
    note,
    advice: note,
  };

  const key = `${sourceId}::${location}::${index}`;
  return {
    key,
    sourceId,
    location,
    gateId,
    gateName,
    opening,
    waterLevel,
    template,
    values,
    declaredEmpty,
    declaredSingleText,
    sourceOrder: index + 1,
  };
}

function normalizeAllowlist(root: unknown): HostAllowlist {
  const record = asRecord(root);
  const imageRaw = firstDefined(
    record?.imageHosts,
    record?.images,
    record?.image,
    record?.allowedImageHosts,
  );
  const linkRaw = firstDefined(
    record?.linkHosts,
    record?.links,
    record?.link,
    record?.allowedLinkHosts,
  );
  const eitherRaw = firstDefined(record?.hosts, record?.allowedHosts);
  const either = Array.isArray(eitherRaw) ? eitherRaw : [];
  const imageHosts = (Array.isArray(imageRaw) ? imageRaw : either)
    .map((entry) => displayString(entry).trim())
    .filter(Boolean);
  const linkHosts = (Array.isArray(linkRaw) ? linkRaw : either)
    .map((entry) => displayString(entry).trim())
    .filter(Boolean);
  const prefixesRaw = firstDefined(
    record?.sameOriginImagePrefixes,
    record?.sameOriginPrefixes,
    record?.publicImagePrefixes,
  );
  const sameOriginImagePrefixes = (Array.isArray(prefixesRaw) ? prefixesRaw : [])
    .map((entry) => displayString(entry).trim())
    .filter(Boolean);
  return { imageHosts, linkHosts, sameOriginImagePrefixes };
}

async function fetchJson(url: URL): Promise<unknown> {
  const response = await fetch(url, {
    cache: 'no-cache',
    credentials: 'same-origin',
    redirect: 'error',
    referrerPolicy: 'no-referrer',
  });
  if (!response.ok) throw new Error(`无法载入 ${url.pathname}（HTTP ${response.status}）`);
  return response.json() as Promise<unknown>;
}

export async function loadDashboardDataset(): Promise<DashboardDataset> {
  const baseUrl = new URL(import.meta.env.BASE_URL || './', document.baseURI);
  const corpusUrl = new URL('data/work-conditions.json', baseUrl);
  const hostsUrl = new URL('data/host-allowlist.json', baseUrl);
  const [corpus, hosts] = await Promise.all([fetchJson(corpusUrl), fetchJson(hostsUrl)]);

  const entries = rootEntries(corpus);
  const conditions: DashboardCondition[] = [];
  for (let index = 0; index < entries.length; index += 1) {
    const condition = normalizeCondition(entries[index], index);
    if (condition) conditions.push(condition);
  }
  const corpusRecord = asRecord(corpus);
  const schemaVersion = typeof corpusRecord?.schemaVersion === 'number' ? corpusRecord.schemaVersion : 1;
  return { schemaVersion, conditions, allowlist: normalizeAllowlist(hosts) };
}

export function defaultTemplateForTests(): string {
  return DEFAULT_TEMPLATE;
}
