import DOMPurify from 'dompurify';
import { normalizeVisibleText, resolveSafeUrl } from '../core/policy';
import { rejectionLabel, sanitizeFragment } from '../core/sanitize';
import type {
  FragmentStatus,
  PublicAttachment,
  RejectCode,
  ResolvedAttachment,
  Scorebook,
  ScorebookItem,
} from '../core/types';

export type SurfaceMode = 'public' | 'preview';

export interface RuntimeItem {
  source: ScorebookItem;
  status: FragmentStatus;
  html: string;
  visibleText: string;
  caption: string;
  voices: string[];
  attachments: ResolvedAttachment[];
  linkTexts: string[];
  attachmentNames: string[];
  rejection?: {
    code: RejectCode;
    label: string;
  };
  visibleTextMatches: boolean;
  attachmentTargetsMatch: boolean;
  runtimeRejected: boolean;
}

export interface LoadedBook {
  book: Scorebook;
  items: RuntimeItem[];
  blockedUrlAttempts: number;
}

export interface AuditReport {
  totalOrderMatches: boolean;
  published: number;
  rejected: number;
  visibleTextAgreement: number;
  attachmentMismatches: number;
  inlineOwnershipMismatches: number;
  inlineStructureMismatches: number;
  voiceMarkerMismatches: number;
  linkTextMismatches: number;
  attachmentNameMismatches: number;
  rejectedWithInteractiveTargets: number;
  rejectedAttachmentIds: number;
  filterCandidatesFromRejected: number;
}

export interface TargetReport {
  id: string;
  declaredTarget: string;
  expectedTargetKey: string;
  actualTargetKey: string;
  actualHref: string;
  matches: boolean;
}

function expectedAttachmentKey(
  attachment: PublicAttachment,
  book: Scorebook,
): string {
  return resolveSafeUrl(
    attachment.declaredTarget,
    document.baseURI,
    book.allowlist,
    attachment.kind === 'audio' ? 'audio' : 'download',
  ).targetKey;
}

export async function loadScorebook(): Promise<LoadedBook> {
  const response = await fetch(new URL('data/scorebook.json', document.baseURI), {
    credentials: 'same-origin',
    cache: 'no-store',
  });
  if (!response.ok) throw new Error(`共享清单载入失败（HTTP ${response.status}）`);
  const book = (await response.json()) as Scorebook;
  let blockedUrlAttempts = 0;
  const items: RuntimeItem[] = [];

  for (const source of [...book.items].sort((left, right) => left.order - right.order)) {
    if (source.status === 'rejected') {
      items.push({
        source,
        status: 'rejected',
        html: '',
        visibleText: '',
        caption: '',
        voices: [],
        attachments: [],
        linkTexts: [],
        attachmentNames: [],
        rejection: source.rejection ?? { code: 'invalid-markup', label: rejectionLabel('invalid-markup') },
        visibleTextMatches: true,
        attachmentTargetsMatch: true,
        runtimeRejected: false,
      });
      continue;
    }

    const result = sanitizeFragment(source.html, document, DOMPurify, {
      baseHref: document.baseURI,
      allowedHosts: book.allowlist,
      fragmentId: source.id,
      portable: false,
      namespaceIds: true,
    });

    if (!result.accepted) {
      blockedUrlAttempts += 1;
      items.push({
        source,
        status: 'rejected',
        html: '',
        visibleText: '',
        caption: '',
        voices: [],
        attachments: [],
        linkTexts: [],
        attachmentNames: [],
        rejection: {
          code: result.code ?? 'invalid-markup',
          label: rejectionLabel(result.code ?? 'invalid-markup'),
        },
        visibleTextMatches: false,
        attachmentTargetsMatch: false,
        runtimeRejected: true,
      });
      continue;
    }

    const attachmentsMatch =
      source.attachments.length === result.attachments.length &&
      source.attachments.every((expected, index) => {
        const actual = result.attachments[index];
        if (!actual || actual.id !== expected.id) return false;
        return actual.targetKey === expectedAttachmentKey(expected, book);
      });
    items.push({
      source,
      status: 'published',
      html: result.html,
      visibleText: result.visibleText,
      caption: result.caption,
      voices: result.voices,
      attachments: result.attachments,
      linkTexts: result.linkTexts,
      attachmentNames: result.attachmentNames,
      visibleTextMatches: result.visibleText === normalizeVisibleText(source.visibleText),
      attachmentTargetsMatch: attachmentsMatch,
      runtimeRejected: false,
    });
  }

  return { book, items, blockedUrlAttempts };
}

export function auditRenderedBook(loaded: LoadedBook, list: HTMLElement): AuditReport {
  const cards = [...list.querySelectorAll<HTMLElement>('.score-card')];
  const byId = new Map(cards.map((card) => [card.dataset.fragmentId ?? '', card]));
  const totalOrderMatches =
    cards.length === loaded.items.length &&
    cards.every((card, index) => card.dataset.fragmentId === loaded.items[index]?.source.id);

  let visibleMatches = 0;
  let visibleChecks = 0;
  let attachmentMismatches = 0;
  let inlineOwnershipMismatches = 0;
  let inlineStructureMismatches = 0;
  let voiceMarkerMismatches = 0;
  let linkTextMismatches = 0;
  let attachmentNameMismatches = 0;
  let rejectedWithInteractiveTargets = 0;
  let rejectedAttachmentIds = 0;

  for (const item of loaded.items) {
    const card = byId.get(item.source.id);
    if (!card) continue;
    if (item.status === 'rejected') {
      if (card.querySelector('a[href], audio[src], source[src], button, input, select, textarea, img')) {
        rejectedWithInteractiveTargets += 1;
      }
      if (card.querySelector('[data-attachment-id]')) rejectedAttachmentIds += 1;
      continue;
    }

    visibleChecks += 1;
    const content = card.querySelector<HTMLElement>('.fragment-content');
    const actualText = normalizeVisibleText(content?.textContent ?? '');
    if (actualText === normalizeVisibleText(item.source.visibleText)) visibleMatches += 1;

    if (item.source.audit?.inlineStructureCount !== undefined) {
      const actualInlineStructure = content?.querySelectorAll(
        'strong, em, b, i, mark, u, s, code, kbd, samp, sub, sup, abbr',
      ).length ?? 0;
      if (actualInlineStructure !== item.source.audit.inlineStructureCount) inlineStructureMismatches += 1;
    }
    if (item.source.audit?.voiceMarkerCount !== undefined) {
      const actualVoiceMarkers = content?.querySelectorAll('[data-voice], .voice').length ?? 0;
      if (actualVoiceMarkers !== item.source.audit.voiceMarkerCount) voiceMarkerMismatches += 1;
    }

    const attachmentNodes = [...card.querySelectorAll<HTMLElement>('[data-attachment-id]')];
    if (attachmentNodes.length !== item.source.attachments.length) attachmentMismatches += 1;
    for (const expected of item.source.attachments) {
      const node = attachmentNodes.find((candidate) => candidate.dataset.attachmentId === expected.id);
      if (!node) {
        attachmentMismatches += 1;
        continue;
      }
      if (!expected.id.startsWith(`${item.source.id}-`)) inlineOwnershipMismatches += 1;
      const expectedKey = expectedAttachmentKey(expected, loaded.book);
      const actualKey = node.dataset.attachmentTarget ?? '';
      if (actualKey !== expectedKey) attachmentMismatches += 1;
    }

    const actualLinkTexts = [...card.querySelectorAll<HTMLAnchorElement>('a[href]')]
      .filter((anchor) => !anchor.hasAttribute('data-attachment-id'))
      .map((anchor) => normalizeVisibleText(anchor.textContent ?? ''))
      .filter(Boolean);
    const expectedLinkTexts = item.source.linkTexts.map(normalizeVisibleText).filter(Boolean);
    if (actualLinkTexts.length !== expectedLinkTexts.length || actualLinkTexts.some((value, index) => value !== expectedLinkTexts[index])) {
      linkTextMismatches += 1;
    }

    const actualAttachmentNames = attachmentNodes.map((node) =>
      normalizeVisibleText(
        node.localName === 'audio'
          ? node.getAttribute('aria-label') ?? node.textContent ?? ''
          : node.textContent ?? node.getAttribute('aria-label') ?? '',
      ),
    );
    if (
      actualAttachmentNames.length !== item.source.attachmentNames.length ||
      actualAttachmentNames.some((value, index) => value !== normalizeVisibleText(item.source.attachmentNames[index] ?? ''))
    ) {
      attachmentNameMismatches += 1;
    }
  }

  const published = loaded.items.filter((item) => item.status === 'published').length;
  const rejected = loaded.items.length - published;
  const publishedBranches = new Set(
    loaded.items.filter((item) => item.status === 'published').map((item) => item.source.branchId),
  );
  const publishedVoices = new Set(
    loaded.items.filter((item) => item.status === 'published').flatMap((item) => item.voices),
  );
  const branchCandidateValues = [
    ...document.querySelectorAll<HTMLOptionElement>('#branch-filter option'),
  ]
    .map((option) => option.value)
    .filter(Boolean);
  const voiceCandidateValues = [
    ...document.querySelectorAll<HTMLOptionElement>('#voice-filter option'),
  ]
    .map((option) => option.value)
    .filter(Boolean);
  const rejectedFragmentIds = loaded.items
    .filter((item) => item.status === 'rejected')
    .map((item) => item.source.id);
  const filterCandidatesFromRejected =
    branchCandidateValues.filter((value) => !publishedBranches.has(value)).length +
    voiceCandidateValues.filter((value) => !publishedVoices.has(value)).length +
    [...branchCandidateValues, ...voiceCandidateValues].filter((value) =>
      rejectedFragmentIds.some((id) => value.includes(id)),
    ).length;

  return {
    totalOrderMatches,
    published,
    rejected,
    visibleTextAgreement: visibleChecks === 0 ? 100 : (visibleMatches / visibleChecks) * 100,
    attachmentMismatches,
    inlineOwnershipMismatches,
    inlineStructureMismatches,
    voiceMarkerMismatches,
    linkTextMismatches,
    attachmentNameMismatches,
    rejectedWithInteractiveTargets,
    rejectedAttachmentIds,
    filterCandidatesFromRejected,
  };
}

export function collectTargetReport(item: RuntimeItem, card: HTMLElement, allowlist: string[]): TargetReport[] {
  if (item.status !== 'published') return [];
  const nodes = [...card.querySelectorAll<HTMLElement>('[data-attachment-id]')];
  return item.source.attachments.map((expected) => {
    const node = nodes.find((candidate) => candidate.dataset.attachmentId === expected.id);
    const expectedKey = resolveSafeUrl(
      expected.declaredTarget,
      document.baseURI,
      allowlist,
      expected.kind === 'audio' ? 'audio' : 'download',
    ).targetKey;
    const actualKey = node?.dataset.attachmentTarget ?? '';
    const actualHref =
      node instanceof HTMLAnchorElement
        ? node.href
        : node instanceof HTMLAudioElement
          ? node.currentSrc || node.src
          : node?.querySelector('source')?.src ?? '';
    return {
      id: expected.id,
      declaredTarget: expected.declaredTarget,
      expectedTargetKey: expectedKey,
      actualTargetKey: actualKey,
      actualHref,
      matches: actualKey === expectedKey,
    };
  });
}
