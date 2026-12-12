import { mkdirSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';

const OUT = join(process.cwd(), 'public', 'graphs');
mkdirSync(OUT, { recursive: true });

const TYPES = ['人员', '机构', '项目', '事件', '资源', '文档', '地点'];
const THEMES = [
  ['社区 01', '研究与洞察'],
  ['社区 02', '产品与交付'],
  ['社区 03', '区域协同'],
  ['社区 04', '供应链'],
  ['社区 05', '人才网络'],
  ['社区 06', '公共事务'],
  ['社区 07', '内容与传播'],
  ['社区 08', '风险与合规'],
  ['社区 09', '客户成功'],
  ['社区 10', '基础设施'],
  ['社区 11', '创新试验'],
  ['社区 12', '伙伴生态'],
  ['社区 13', '知识资产'],
  ['社区 14', '城市节点']
];
const ROLE_PREFIX = ['跨区域协同', '重点推进', '长期跟踪', '联合研究', '关键交付', '边界重排', '资源调度', '风险复核'];
const NOUNS = ['协作计划', '联络人', '资料档案', '交付节点', '评审记录', '现场任务', '知识条目', '关联资源', '观察指标', '工作小组'];

const SPECS = [
  { id: 'community-800', name: '社区协作全景', nodes: 800, edges: 1760, communities: 6, variant: 'standard', eyebrow: '默认视图', description: '六个业务社区及其跨社区协作关系，适合日常编校。' },
  { id: 'dense-2400', name: '高密度社区', nodes: 2400, edges: 5200, communities: 10, variant: 'dense', eyebrow: '高密度', description: '局部节点极密，包含长标签与坐标重合样本。' },
  { id: 'large-6000', name: '超大规模网络', nodes: 6000, edges: 12000, communities: 14, variant: 'standard', eyebrow: '性能边界', description: '6000 节点与 12000 条连线的完整生产规模。' },
  { id: 'boundary-3500', name: '社区边界重排', nodes: 3500, edges: 7200, communities: 12, variant: 'combo', eyebrow: '边界重摆', description: '高密度、长标签与重合节点同时出现，用于边界编辑。' },
  { id: 'overlap-1400', name: '重合坐标样本', nodes: 1400, edges: 2400, communities: 9, variant: 'overlap', eyebrow: '特殊形态', description: '多组节点共享坐标，以堆叠标识保持完整覆盖。' },
  { id: 'equal-strength', name: '等强度样本', nodes: 900, edges: 1260, communities: 7, variant: 'equal', eyebrow: '特殊形态', description: '全部连线强度一致，用于校验强度区间过滤。' },
  { id: 'long-label-1200', name: '长标签专题', nodes: 1200, edges: 2200, communities: 8, variant: 'long', eyebrow: '长文本', description: '名称与备注均较长，完整内容保留在悬停详情中。' },
  { id: 'single-node', name: '单节点样本', nodes: 1, edges: 0, communities: 1, variant: 'single', eyebrow: '特殊形态', description: '仅含一个节点且没有连线，画布仍应正常呈现。' }
];

function mulberry32(seed) {
  return function random() {
    let t = (seed += 0x6d2b79f5);
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

function hashSeed(text) {
  let h = 2166136261;
  for (let i = 0; i < text.length; i++) {
    h ^= text.charCodeAt(i);
    h = Math.imul(h, 16777619);
  }
  return h >>> 0;
}

function splitCount(total, parts) {
  const base = Math.floor(total / parts);
  let remainder = total % parts;
  return Array.from({ length: parts }, () => base + (remainder-- > 0 ? 1 : 0));
}

function makeName(type, communityIndex, index, variant, random) {
  const prefix = ROLE_PREFIX[(index + communityIndex) % ROLE_PREFIX.length];
  const noun = NOUNS[(index * 3 + communityIndex) % NOUNS.length];
  if (variant === 'long' || (variant === 'combo' && index % 3 === 0)) {
    const tails = [
      '的完整责任链与上下游协作记录',
      '在跨区迁移过程中的观察结论与后续安排',
      '关联资源清单、交付窗口和现场确认人',
      '季度复盘材料及需要持续跟踪的边界事项'
    ];
    return `${prefix}${noun}「${communityIndex + 1}-${String(index + 1).padStart(3, '0')}」${tails[Math.floor(random() * tails.length)]}`.slice(0, 60);
  }
  return `${prefix}${noun} ${String(communityIndex + 1).padStart(2, '0')}-${String(index + 1).padStart(3, '0')}`;
}

function makeLabel(variant, random, index) {
  if (variant !== 'long' && variant !== 'combo') {
    return index % 17 === 0 ? '需在编辑视图中核对社区归属与边界连线' : undefined;
  }
  if (index % 5 === 0) {
    return undefined;
  }
  return `长标签：该记录同时连接现场执行、资料归档与跨社区审批环节；编辑时请保留原始关联，并通过悬停详情核对完整名称与备注。`;
}

function generate(spec) {
  const random = mulberry32(hashSeed(spec.id));
  const nodes = [];
  const edges = [];
  const desiredCommunities = Math.min(spec.communities, spec.nodes);
  const sizes = splitCount(spec.nodes, desiredCommunities);
  const communityNodes = Array.from({ length: desiredCommunities }, () => []);
  const spacing = spec.variant === 'dense' || spec.variant === 'combo' ? 8.5 : 11.5;
  const blocks = [];

  let nodeCounter = 0;
  for (let communityIndex = 0; communityIndex < desiredCommunities; communityIndex++) {
    const size = sizes[communityIndex];
    const cols = Math.max(1, Math.ceil(Math.sqrt(size * 1.18)));
    const rows = Math.ceil(size / cols);
    const localSpacing = communityIndex < 2 && (spec.variant === 'dense' || spec.variant === 'combo') ? 7.2 : spacing;
    blocks.push({ cols, rows, width: (cols - 1) * localSpacing, height: (rows - 1) * localSpacing, localSpacing });
    for (let i = 0; i < size; i++) {
      const col = i % cols;
      const row = Math.floor(i / cols);
      const jitter = spec.variant === 'single' ? 0 : 0.9;
      const x = col * localSpacing + (random() - 0.5) * jitter;
      const y = row * localSpacing + (random() - 0.5) * jitter;
      const node = {
        id: `n${spec.id}-${String(nodeCounter + 1).padStart(5, '0')}`,
        name: makeName(TYPES[nodeCounter % TYPES.length], communityIndex, i, spec.variant, random),
        type: TYPES[(communityIndex * 2 + i * 3) % TYPES.length],
        x,
        y,
        community: THEMES[communityIndex][0],
        communityLabel: THEMES[communityIndex][1]
      };
      const label = makeLabel(spec.variant, random, i);
      if (label) node.label = label;
      nodes.push(node);
      communityNodes[communityIndex].push(node);
      nodeCounter++;
    }
  }

  if (spec.variant !== 'single') {
    const blockGap = spec.nodes > 3000 ? 44 : 58;
    const blockCols = Math.ceil(Math.sqrt(desiredCommunities * 1.45));
    const rows = Math.ceil(desiredCommunities / blockCols);
    const maxW = Math.max(...blocks.map((b) => b.width));
    const maxH = Math.max(...blocks.map((b) => b.height));
    const cellW = maxW + blockGap;
    const cellH = maxH + blockGap;
    const worldW = blockCols * cellW;
    const worldH = rows * cellH;
    let cursor = 0;
    for (let communityIndex = 0; communityIndex < desiredCommunities; communityIndex++) {
      const block = blocks[communityIndex];
      const slotCol = cursor % blockCols;
      const slotRow = Math.floor(cursor / blockCols);
      const offsetX = slotCol * cellW + (maxW - block.width) / 2;
      const offsetY = slotRow * cellH + (maxH - block.height) / 2;
      for (const node of communityNodes[communityIndex]) {
        node.x += offsetX - worldW / 2;
        node.y += offsetY - worldH / 2;
      }
      cursor++;
    }

    if (spec.variant === 'overlap' || spec.variant === 'combo' || spec.variant === 'dense') {
      const groupCount = spec.variant === 'overlap' ? 42 : spec.variant === 'combo' ? 26 : 12;
      let group = 0;
      for (let communityIndex = 0; communityIndex < desiredCommunities && group < groupCount; communityIndex += 2) {
        const list = communityNodes[communityIndex];
        for (let i = 9; i + 2 < list.length && group < groupCount; i += Math.max(13, Math.floor(list.length / 5))) {
          const anchor = list[i];
          const copies = group % 3 === 0 ? 3 : 2;
          for (let c = 1; c <= copies; c++) {
            list[i + c].x = anchor.x;
            list[i + c].y = anchor.y;
          }
          group++;
        }
      }
    }
  }

  const edgeKeys = new Set();
  const addEdge = (sourceNode, targetNode, strengthOverride) => {
    if (!sourceNode || !targetNode || sourceNode === targetNode) return false;
    if (edges.length >= spec.edges) return false;
    const key = sourceNode.id < targetNode.id ? `${sourceNode.id}|${targetNode.id}` : `${targetNode.id}|${sourceNode.id}`;
    if (edgeKeys.has(key)) return false;
    edgeKeys.add(key);
    const strength = spec.variant === 'equal' ? 0.5 : strengthOverride ?? Math.round((0.06 + random() * 0.94) * 100) / 100;
    edges.push({ id: `e${spec.id}-${String(edges.length + 1).padStart(5, '0')}`, source: sourceNode.id, target: targetNode.id, strength });
    return true;
  };

  for (const list of communityNodes) {
    for (let i = 1; i < list.length; i++) {
      addEdge(list[i - 1], list[i]);
    }
  }

  let attempts = 0;
  while (edges.length < spec.edges && attempts < spec.edges * 30) {
    attempts++;
    const communityIndex = Math.floor(random() * desiredCommunities);
    const sourceList = communityNodes[communityIndex];
    if (!sourceList.length) continue;
    const cross = desiredCommunities > 1 && random() < 0.17;
    const targetList = cross ? communityNodes[Math.floor(random() * desiredCommunities)] : sourceList;
    if (!targetList.length) continue;
    const sourceNode = sourceList[Math.floor(random() * sourceList.length)];
    const targetNode = targetList[Math.floor(random() * targetList.length)];
    addEdge(sourceNode, targetNode);
  }

  return {
    id: spec.id,
    name: spec.name,
    description: spec.description,
    generatedAt: '2026-12-12',
    nodes,
    edges
  };
}

const catalog = {
  generatedAt: '2026-12-12',
  graphs: SPECS.map(({ id, name, description, nodes, edges, communities, variant, eyebrow }) => ({
    id,
    name,
    description,
    nodeCount: nodes,
    edgeCount: edges,
    communityCount: Math.min(communities, nodes),
    eyebrow,
    variant
  }))
};

writeFileSync(join(OUT, 'catalog.json'), JSON.stringify(catalog), 'utf8');
for (const spec of SPECS) {
  const graph = generate(spec);
  writeFileSync(join(OUT, `${spec.id}.json`), JSON.stringify(graph), 'utf8');
  console.log(`${spec.id}: ${graph.nodes.length} nodes, ${graph.edges.length} edges`);
}
