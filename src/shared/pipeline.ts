import type {
  Dataset, PipelineResult, RawFragment, FragmentVerdict, VerdictCategory,
} from './types';
import { repairEntities, type EntityRepair } from './entities';
import { buildSafeHtml } from './parser';
import { createImagePolicy } from './url-policy';
import { buildRewriteMap } from './illustrations';

export const CATEGORY_LABEL: Record<VerdictCategory, string> = {
  'ok-clean': '保留：内容合规',
  'ok-entity-repaired': '保留：字符实体已修复',
  'ok-attribute-repaired': '保留：属性分隔写法已修复',
  'ok-structure-closed': '保留：未闭合结构已自动闭合',
  'reject-illegal-host': '拒绝：插画主机不在公开清单',
  'reject-internal-address': '拒绝：插画指向内部地址',
  'reject-unsafe-markup': '拒绝：含不安全标记',
  'review-unclosed-structure': '人工复核：存在未闭合结构',
  'review-unknown-namespace': '人工复核：未知命名空间',
  'review-ambiguous-entity': '人工复核：无法确认的字符实体',
  'internal-prep-section': '内部：筹备区段不可公开',
};

const PREP_MARKER_DEFAULT = 'PREP-SECTION';

export function substituteActivityName(html: string, activityName: string): string {
  return html
    .replaceAll('{{活动名称}}', activityName)
    .replaceAll('{{activityName}}', activityName)
    .replaceAll('{ACTIVITY}', activityName);
}

function placeholderHtml(fragment: RawFragment, label: string, reason: string): string {
  return `<figure class="rejected-placeholder" data-fragment="${fragment.id}">` +
    `<div class="rejected-icon" aria-hidden="true">!</div>` +
    `<figcaption><strong>${label}</strong>` +
    `<span>片段编号 ${fragment.id}：${reason}</span></figcaption></figure>`;
}

export function processFragment(
  fragment: RawFragment,
  dataset: Pick<Dataset, 'manifest' | 'scope' | 'activities'>,
): PipelineResult {
  const activity = dataset.activities.find((a) => a.id === fragment.activityId);
  const activityName = activity?.name ?? '未知活动';
  const policy = createImagePolicy(dataset.manifest, buildRewriteMap(dataset.manifest));
  const entityRepair: EntityRepair = { repaired: 0, ambiguous: 0 };

  const substituted = substituteActivityName(fragment.html, activityName);
  const withEntities = repairEntities(substituted, entityRepair);
  const parsed = buildSafeHtml(withEntities, {
    isAllowedImage: (url) => policy.check(url),
    rewriteImage: (url) => policy.rewrite(url),
  });

  const hasIllegalHost = parsed.rejectedImages.some((r) => r.reason === 'illegal-host' || r.reason === 'host-mismatch-manifest' || r.reason === 'unsafe-scheme' || r.reason === 'unparseable-url');
  const hasInternal = parsed.rejectedImages.some((r) => r.reason === 'internal-address');

  let verdict: FragmentVerdict['verdict'];
  let category: VerdictCategory;
  let reason: string;

  if (fragment.prep) {
    verdict = 'internal';
    category = 'internal-prep-section';
    reason = '筹备区段：招募方案与预算口径未定稿，仅限内部查看';
  } else if (hasInternal) {
    verdict = 'reject';
    category = 'reject-internal-address';
    reason = '插画引用指向内部地址，禁止公开';
  } else if (hasIllegalHost) {
    verdict = 'reject';
    category = 'reject-illegal-host';
    reason = '插画来源主机不在已声明公开主机清单内';
  } else if (parsed.unsafe) {
    verdict = 'reject';
    category = 'reject-unsafe-markup';
    reason = '含脚本、事件处理或其他不安全标记';
  } else if (parsed.unknownNamespaces > 0) {
    verdict = 'review';
    category = 'review-unknown-namespace';
    reason = '出现无法识别的命名空间前缀，需人工确认语义';
  } else if (entityRepair.ambiguous > 0) {
    verdict = 'review';
    category = 'review-ambiguous-entity';
    reason = '存在无法确认的字符实体，已按安全方式转义';
  } else if (parsed.autoClosed > 0) {
    verdict = 'review';
    category = 'review-unclosed-structure';
    reason = '检测到未闭合结构，已按嵌套规则自动闭合';
  } else if (entityRepair.repaired > 0) {
    verdict = 'retain';
    category = 'ok-entity-repaired';
    reason = '变形字符实体已按标准实体修复';
  } else if (parsed.attributeRepairs > 0) {
    verdict = 'retain';
    category = 'ok-attribute-repaired';
    reason = '属性分隔变形已按标准属性写法修复';
  } else {
    verdict = 'retain';
    category = 'ok-clean';
    reason = '片段结构完整，直接保留';
  }

  const fragmentVerdict: FragmentVerdict = {
    fragmentId: fragment.id,
    activityId: fragment.activityId,
    index: fragment.index,
    verdict,
    category,
    reason,
    prep: fragment.prep ?? false,
    features: parsed.features,
  };

  if (verdict === 'internal') {
    return { fragment, verdict: fragmentVerdict, safeHtml: '', publicVisible: false };
  }

  let safeHtml: string;
  if (verdict === 'reject') {
    const label = category === 'reject-internal-address' ? '内部插画已拦截' : '外链插画已拦截';
    safeHtml = placeholderHtml(fragment, label, reason);
    fragmentVerdict.placeholder = label;
  } else {
    const banner = verdict === 'review'
      ? `<div class="review-banner" data-fragment="${fragment.id}">待人工复核 · ${reason}</div>`
      : '';
    safeHtml = `<section class="fragment" data-fragment="${fragment.id}" data-verdict="${verdict}">${banner}${parsed.html}</section>`;
  }

  return { fragment, verdict: fragmentVerdict, safeHtml, publicVisible: true };
}

export function runPipeline(dataset: Dataset): PipelineResult[] {
  const marker = dataset.scope.prepSectionMarker || PREP_MARKER_DEFAULT;
  return dataset.fragments.map((fragment) => {
    const marked = fragment.prep || fragment.html.includes(marker);
    return processFragment({ ...fragment, prep: marked }, dataset);
  });
}
