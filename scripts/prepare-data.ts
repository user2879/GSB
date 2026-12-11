import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { Buffer } from 'node:buffer';
import createDOMPurify from 'dompurify';
import { JSDOM } from 'jsdom';
import { declarationTargetKey, normalizeHosts, normalizeVisibleText } from '../src/core/policy';
import { rejectionLabel, sanitizeFragment } from '../src/core/sanitize';
import type {
  DeclarationsFile,
  FragmentDeclaration,
  HostAllowlist,
  PublicAttachment,
  RawCorpus,
  RawFragment,
  Scorebook,
  ScorebookItem,
} from '../src/core/types';

const corpusPath = process.env.FRAGMENTS_FILE ?? 'data/fragment-corpus.json';
const declarationsPath = process.env.DECLARATIONS_FILE ?? 'data/declarations.json';
const allowlistPath = process.env.ALLOWLIST_FILE ?? 'data/host-allowlist.json';
const outputPath = process.env.SCOREBOOK_OUTPUT ?? 'public/data/scorebook.json';
const reportPath = process.env.SCOREBOOK_REPORT ?? 'reports/corpus-build-report.json';
const baseHref = 'https://scorebook.invalid/';

async function readJson<T>(path: string): Promise<T> {
  return JSON.parse(await readFile(path, 'utf8')) as T;
}

function asCorpus(value: RawCorpus | RawFragment[]): RawFragment[] {
  return Array.isArray(value) ? value : value.fragments;
}

function asDeclarations(value: DeclarationsFile | FragmentDeclaration[]): FragmentDeclaration[] {
  return Array.isArray(value) ? value : value.fragments;
}

function sameStringArray(left: string[], right: string[]): boolean {
  return left.length === right.length && left.every((value, index) => value === right[index]);
}

async function main(): Promise<void> {
  const corpusRaw = await readJson<RawCorpus | RawFragment[]>(corpusPath);
  const declarationsRaw = await readJson<DeclarationsFile | FragmentDeclaration[]>(declarationsPath);
  const allowlistRaw = await readJson<HostAllowlist | string[]>(allowlistPath);
  const fragments = asCorpus(corpusRaw);
  const declarations = asDeclarations(declarationsRaw);
  const allowlist = normalizeHosts(allowlistRaw);
  const declarationById = new Map(declarations.map((entry) => [entry.id, entry]));

  if (fragments.length < 400 || fragments.length > 800) {
    throw new Error(`片段语料必须为 400–800 条，当前为 ${fragments.length} 条`);
  }
  if (new Set(fragments.map((fragment) => fragment.id)).size !== fragments.length) {
    throw new Error('片段编号存在重复');
  }

  fragments.sort((left, right) => left.order - right.order || left.id.localeCompare(right.id));
  const dom = new JSDOM('<!doctype html><html><body></body></html>', { url: baseHref });
  const purifier = createDOMPurify(dom.window as never);
  const items: ScorebookItem[] = [];

  let legalDeclarations = 0;
  let visibleMatches = 0;
  let attachmentMismatches = 0;
  let retentionChecks = 0;
  let retentionHits = 0;
  let sourceBytesMin = Number.POSITIVE_INFINITY;
  let sourceBytesMax = 0;

  for (const fragment of fragments) {
    const declaration = declarationById.get(fragment.id);
    const sourceBytes = Buffer.byteLength(fragment.html, 'utf8');
    sourceBytesMin = Math.min(sourceBytesMin, sourceBytes);
    sourceBytesMax = Math.max(sourceBytesMax, sourceBytes);
    if (sourceBytes < 1024 || sourceBytes > 24 * 1024) {
      throw new Error(`${fragment.id} 源片段大小为 ${sourceBytes} B，超出 1–24 KiB 范围`);
    }

    const result = sanitizeFragment(fragment.html, dom.window.document, purifier as never, {
      baseHref,
      allowedHosts: allowlist,
      fragmentId: fragment.id,
      portable: true,
      namespaceIds: false,
    });

    const expectedStatus = declaration?.expectedStatus;
    if (expectedStatus === 'published') {
      legalDeclarations += 1;
      if (!result.accepted) {
        throw new Error(`${fragment.id} 被判定为合法却被净化器拒绝：${result.code} ${result.detail ?? ''}`);
      }

      const expectedVisibleText = normalizeVisibleText(declaration?.visibleText ?? '');
      const visibleTextMatches = result.visibleText === expectedVisibleText;
      if (visibleTextMatches) visibleMatches += 1;
      else throw new Error(`${fragment.id} 的可见文字与声明不一致`);

      const expectedCaption = normalizeVisibleText(declaration?.caption ?? '');
      if (result.caption !== expectedCaption) {
        throw new Error(`${fragment.id} 的图注与声明不一致：${result.caption} / ${expectedCaption}`);
      }

      const expectedVoices = declaration?.voices ?? [];
      if (expectedVoices.some((voice) => !result.voices.includes(voice))) {
        throw new Error(`${fragment.id} 的声部标记与声明不一致`);
      }
      if (
        declaration?.inlineStructureCount !== undefined &&
        declaration.inlineStructureCount !== result.inlineStructureCount
      ) {
        throw new Error(`${fragment.id} 的行内结构与声明不一致`);
      }
      if (declaration?.voiceMarkerCount !== undefined && declaration.voiceMarkerCount !== result.voiceMarkerCount) {
        throw new Error(`${fragment.id} 的声部标记数量与声明不一致`);
      }

      if (declaration?.linkTexts && !sameStringArray(result.linkTexts, declaration.linkTexts)) {
        throw new Error(`${fragment.id} 的图注链接文字被裁剪或改写`);
      }
      if (declaration?.attachmentNames && !sameStringArray(result.attachmentNames, declaration.attachmentNames)) {
        throw new Error(`${fragment.id} 的附件显示名被裁剪或改写`);
      }

      const expectedAttachments = declaration?.attachments ?? [];
      let itemAttachmentMismatch = false;
      if (expectedAttachments.length !== result.attachments.length) {
        itemAttachmentMismatch = true;
      } else {
        for (const expected of expectedAttachments) {
          const actual = result.attachments.find((attachment) => attachment.id === expected.id);
          const expectedKey = declarationTargetKey(expected.target, baseHref, allowlist);
          if (!actual || actual.targetKey !== expectedKey) itemAttachmentMismatch = true;
          if (!actual || (expected.displayName && actual.displayName !== expected.displayName)) itemAttachmentMismatch = true;
        }
      }
      if (itemAttachmentMismatch) {
        attachmentMismatches += 1;
        throw new Error(`${fragment.id} 的附件落定目标与声明不一致`);
      }

      if (expectedCaption) {
        retentionChecks += 1;
        if (result.caption === expectedCaption) retentionHits += 1;
      }
      if (expectedVoices.length) {
        retentionChecks += 1;
        if (expectedVoices.every((voice) => result.voices.includes(voice))) retentionHits += 1;
      }
      if (expectedAttachments.length) {
        retentionChecks += 1;
        if (!itemAttachmentMismatch) retentionHits += 1;
      }
    }

    if (expectedStatus === 'rejected' && result.accepted) {
      throw new Error(`${fragment.id} 被声明为对抗片段但净化器未拒绝`);
    }

    if (result.accepted) {
      const attachments: PublicAttachment[] = result.attachments.map((attachment) => ({
        id: attachment.id,
        declaredTarget: attachment.declaredTarget,
        targetKey: attachment.targetKey,
        resolvedTarget: attachment.declaredTarget,
        displayName: attachment.displayName,
        kind: attachment.kind,
      }));
      items.push({
        id: fragment.id,
        order: fragment.order,
        branchId: fragment.branchId,
        branchName: fragment.branchName,
        status: 'published',
        voices: result.voices,
        caption: result.caption,
        visibleText: result.visibleText,
        html: result.html,
        attachments,
        linkTexts: result.linkTexts,
        attachmentNames: result.attachmentNames,
        sourceBytes,
        audit: declaration
          ? {
              declaredVisibleText: normalizeVisibleText(declaration.visibleText ?? ''),
              visibleTextMatches: result.visibleText === normalizeVisibleText(declaration.visibleText ?? ''),
              attachmentTargetsMatch: true,
              expectedAttachments: declaration.attachments ?? [],
              inlineStructureCount: result.inlineStructureCount,
              voiceMarkerCount: result.voiceMarkerCount,
            }
          : undefined,
      });
    } else {
      items.push({
        id: fragment.id,
        order: fragment.order,
        branchId: fragment.branchId,
        branchName: fragment.branchName,
        status: 'rejected',
        voices: [],
        caption: '',
        visibleText: '',
        html: '',
        attachments: [],
        linkTexts: [],
        attachmentNames: [],
        sourceBytes,
        rejection: {
          code: result.code ?? 'invalid-markup',
          label: rejectionLabel(result.code ?? 'invalid-markup'),
        },
      });
    }
  }

  const published = items.filter((item) => item.status === 'published').length;
  const rejected = items.length - published;
  const visibleTextAgreement = legalDeclarations === 0 ? 100 : (visibleMatches / legalDeclarations) * 100;
  const captionVoiceAttachmentRetention = retentionChecks === 0 ? 100 : (retentionHits / retentionChecks) * 100;
  if (attachmentMismatches !== 0 || visibleTextAgreement < 99.5 || captionVoiceAttachmentRetention < 96) {
    throw new Error(
      `验收阈值未满足：attachmentMismatches=${attachmentMismatches}, visible=${visibleTextAgreement}, retention=${captionVoiceAttachmentRetention}`,
    );
  }

  const scorebook: Scorebook = {
    version: 1,
    allowlist,
    summary: {
      total: items.length,
      published,
      rejected,
      visibleTextAgreement,
      attachmentMismatches,
      captionVoiceAttachmentRetention,
    },
    items,
  };
  const report = {
    generatedAt: new Date().toISOString(),
    corpusPath,
    declarationsPath,
    allowlistPath,
    total: items.length,
    published,
    rejected,
    sourceBytesMin,
    sourceBytesMax,
    visibleTextAgreement,
    attachmentMismatches,
    captionVoiceAttachmentRetention,
    rejectedItems: items
      .filter((item) => item.status === 'rejected')
      .map((item) => ({ id: item.id, code: item.rejection?.code })),
  };

  await mkdir('public/data', { recursive: true });
  await mkdir('reports', { recursive: true });
  await writeFile(outputPath, `${JSON.stringify(scorebook)}\n`);
  await writeFile(reportPath, `${JSON.stringify(report, null, 2)}\n`);
  await writeFile('reports/corpus-summary.json', `${JSON.stringify(report, null, 2)}\n`);
  process.stdout.write(
    `prepared ${items.length} items (${published} published, ${rejected} rejected); ` +
      `visible=${visibleTextAgreement.toFixed(2)}%; attachmentMismatches=${attachmentMismatches}; ` +
      `retention=${captionVoiceAttachmentRetention.toFixed(2)}%; size=${sourceBytesMin}–${sourceBytesMax} B\n`,
  );
}

await main();
