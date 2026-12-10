/**
 * 注释弹窗渲染内核的共享类型。
 * 内核不依赖任何 DOM 写入 API：字符串先被解析为 IR，再由 DOM 适配层用
 * createElement / textContent 构建节点，从结构上杜绝批注内容触发脚本。
 */

export type IconDecision = 'show' | 'placeholder';

/** 语料中一条被标注的合法结构（保留率统计分母的最小单位）。 */
export type LegalStructureKind =
  | 'bold'
  | 'ordered-list'
  | 'unordered-list'
  | 'link'
  | 'icon';

export interface LegalStructureLabel {
  /** 语料内唯一标注 id，便于逐条核对。 */
  id: string;
  kind: LegalStructureKind;
  /** bold / link 的可见文字；list 为整段文字（items 另有逐条文本）。 */
  text?: string;
  /** link 的原始 href。 */
  href?: string;
  /** icon 的原始 URL。 */
  url?: string;
  /** 列表条目原文，顺序即文档顺序。 */
  items?: string[];
}

/** 语料中每个图标条目的标注结果（显示 / 占位二选一）。 */
export interface IconLabel {
  id: string;
  /** 图标原始地址（可能是畸形、协议相对、带用户信息或非标准端口）。 */
  url: string;
  /** 标注口径下的确定结果。 */
  expected: IconDecision;
  /** 判定理由，供审计报告阅读。 */
  reason: string;
}

export type CommentCategory = 'legal' | 'mixed' | 'adversarial';

export interface MapObjectRef {
  id: string;
  kind: 'pipe-well' | 'slope-point' | 'valve' | 'monitor' | 'other';
  name: string;
  /** 地图 SVG 坐标系中的位置（0..100）；渲染结果不得依赖该坐标。 */
  x: number;
  y: number;
}

/** 一条批注语料。source 为标注员写入的原始富文本标记。 */
export interface AnnotationComment {
  id: string;
  object: MapObjectRef;
  source: string;
  category: CommentCategory;
  /** 对抗手法标签，仅用于语料组织与报告。 */
  attackTags: string[];
  /** 标注为合法、应保留的结构（分母）。 */
  legalStructures: LegalStructureLabel[];
  /** 全部图标条目及其确定结果。 */
  icons: IconLabel[];
  /** 标注口径的逐字可见文字（仅去掉不安全标记本身之后的全部文字）。 */
  expectedVisibleText: string;
}

export interface IconWhitelist {
  version: number;
  /** 允许显示的外部图标主机，主机精确匹配，小写、不含端口/用户信息/路径。 */
  hosts: string[];
  updatedAt: string;
  note?: string;
}

/** 净化后的中间表示节点。 */
export type IRNode =
  | { kind: 'text'; value: string }
  | {
      kind: 'element';
      tag: SafeTag;
      attrs: Record<string, string>;
      children: IRNode[];
    };

export type SafeTag =
  | 'p'
  | 'br'
  | 'div'
  | 'span'
  | 'strong'
  | 'b'
  | 'em'
  | 'i'
  | 'ul'
  | 'ol'
  | 'li'
  | 'a'
  | 'img';

export interface IconLedgerEntry {
  index: number;
  url: string;
  decision: IconDecision;
  host: string | null;
  reason: string;
}

export interface RenderCounts {
  strong: number;
  em: number;
  orderedList: number;
  unorderedList: number;
  listItem: number;
  link: number;
  iconShow: number;
  iconPlaceholder: number;
}

export interface SanitizeResult {
  nodes: IRNode[];
  /** 按文档顺序拼接的全部可见文字（与 DOM textContent 口径一致）。 */
  text: string;
  icons: IconLedgerEntry[];
  counts: RenderCounts;
}

/** 供指标核对使用的结构出现记录（IR 与真实 DOM 可产出同一形状）。 */
export interface StructureOccurrence {
  kind: LegalStructureKind;
  text?: string;
  href?: string;
  url?: string;
  items?: string[];
  decision?: IconDecision;
}

export interface RenderSignature {
  text: string;
  structures: StructureOccurrence[];
  icons: IconLedgerEntry[];
  counts: RenderCounts;
}
