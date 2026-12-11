import { mkdir, writeFile } from 'node:fs/promises';
import { Buffer } from 'node:buffer';
import { JSDOM } from 'jsdom';

const args = new Map(
  process.argv.slice(2).map((value) => {
    const [key, ...rest] = value.replace(/^--/, '').split('=');
    return [key, rest.join('=')];
  }),
);
const requestedCount = Number(args.get('count') ?? process.env.CORPUS_SIZE ?? 480);
const count = Number.isFinite(requestedCount) ? Math.max(480, Math.min(800, Math.trunc(requestedCount))) : 480;
const dom = new JSDOM('<!doctype html><html><body></body></html>');
const documentRef = dom.window.document;

const branches = [
  { id: 'B01', name: '云间分团', director: '沈知遥', room: '一号排练厅' },
  { id: 'B02', name: '江畔分团', director: '顾闻舟', room: '二号排练厅' },
  { id: 'B03', name: '青禾分团', director: '林见秋', room: '合唱教室甲' },
  { id: 'B04', name: '松风分团', director: '周予安', room: '合唱教室乙' },
  { id: 'B05', name: '晨星分团', director: '许清和', room: '小剧场' },
  { id: 'B06', name: '苇岸分团', director: '陆文澜', room: '音乐教室三' },
  { id: 'B07', name: '远帆分团', director: '程叙白', room: '综合排练室' },
  { id: 'B08', name: '春山分团', director: '宋明澈', room: '社区礼堂' },
];

const voiceGroups = [
  ['女高音', '女低音'],
  ['男高音', '男低音'],
  ['女高音', '男高音'],
  ['女低音', '男低音'],
  ['钢琴伴奏', '指挥'],
  ['女高音', '女低音', '男高音', '男低音'],
];

const lyricFragments = [
  '山色落进清晨的和声',
  '江水在低声部回旋',
  '让呼吸沿着长音向前',
  '听见远处木叶轻轻应和',
  '第二乐句收在弱拍',
  '高声部保持明亮的音色',
  '低声部不要抢在换气之前',
  '返场段落从第三小节重新进入',
  '桥段需要更克制的力度',
  '结尾和弦延长两拍',
  '钢琴先给出半拍提示',
  '男低音从“春山”二字进入',
];

const keywords = ['返场', '换气', '弱拍', '长音', '桥段', '结尾和弦', '声部分隔', '排练提示'];
const allowedHosts = ['downloads.example.test', 'media.example.test'];
const inlineAudio = 'data:audio/wav;base64,UklGRiQAAABXQVZFZm10IBAAAAABAAEAQB8AAEAfAAABAAgAZGF0YQAAAAA=';

function mulberry32(seed) {
  let value = seed >>> 0;
  return () => {
    value += 0x6d2b79f5;
    let t = value;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
  };
}

const random = mulberry32(0x5c0a1e);

function pick(list, index) {
  return list[index % list.length];
}

function makeWav(frequency, seconds = 0.36) {
  const sampleRate = 8000;
  const samples = Math.max(1, Math.floor(sampleRate * seconds));
  const bytes = Buffer.alloc(44 + samples * 2);
  bytes.write('RIFF', 0, 'ascii');
  bytes.writeUInt32LE(36 + samples * 2, 4);
  bytes.write('WAVE', 8, 'ascii');
  bytes.write('fmt ', 12, 'ascii');
  bytes.writeUInt32LE(16, 16);
  bytes.writeUInt16LE(1, 20);
  bytes.writeUInt16LE(1, 22);
  bytes.writeUInt32LE(sampleRate, 24);
  bytes.writeUInt32LE(sampleRate * 2, 28);
  bytes.writeUInt16LE(2, 32);
  bytes.writeUInt16LE(16, 34);
  bytes.write('data', 36, 'ascii');
  bytes.writeUInt32LE(samples * 2, 40);
  for (let index = 0; index < samples; index += 1) {
    const envelope = Math.sin((Math.PI * index) / samples) ** 2;
    const sample = Math.round(Math.sin((2 * Math.PI * frequency * index) / sampleRate) * 4200 * envelope);
    bytes.writeInt16LE(sample, 44 + index * 2);
  }
  return bytes;
}

function makeDiagram(index) {
  const colors = ['#7f2f2a', '#2d5a4a', '#7b5e35', '#4f4b79'];
  const color = colors[index % colors.length];
  return `<svg xmlns="http://www.w3.org/2000/svg" width="420" height="112" viewBox="0 0 420 112" role="img" aria-label="第${index + 1}分团声部分隔示意">
  <rect x="1" y="1" width="418" height="110" rx="5" fill="#fffdf8" stroke="#cbbda6"/>
  <line x1="26" y1="28" x2="394" y2="28" stroke="${color}" stroke-width="2"/>
  <line x1="26" y1="56" x2="394" y2="56" stroke="${color}" stroke-width="1" stroke-dasharray="5 5"/>
  <line x1="26" y1="84" x2="394" y2="84" stroke="${color}" stroke-width="2"/>
  <text x="34" y="22" fill="${color}" font-size="12" font-family="sans-serif">女高音 / 女低音</text>
  <text x="34" y="50" fill="${color}" font-size="12" font-family="sans-serif">男高音 / 男低音</text>
  <text x="34" y="105" fill="${color}" font-size="12" font-family="sans-serif">钢琴伴奏 · 第 ${index + 1} 分团</text>
  <circle cx="378" cy="56" r="7" fill="none" stroke="${color}" stroke-width="2"/>
</svg>`;
}

function visualSection({ id, branch, index, voices, captionLead, lyric, tone, attachment }) {
  const voiceMarkup = voices
    .map((voice) => `<span class="voice" data-voice="${voice}">${voice}</span>`)
    .join(' ');
  return `<section class="score-fragment" aria-label="${branch.name}谱页片段">
  <p>${voiceMarkup} <strong>${captionLead}</strong>：${lyric}。<em>${tone}</em></p>
  <figure>
    <a href="https://downloads.example.test/illustrations/${branch.id.toLowerCase()}.svg?from=scorebook&amp;fragment=${id}" target="_blank" rel="noopener"><svg viewBox="0 0 360 80" width="360" height="80" aria-label="声部分隔示意"><path d="M12 22 H348" stroke="#7f2f2a" stroke-width="2"/><path d="M12 40 H348" stroke="#2d5a4a" stroke-dasharray="6 4"/><path d="M12 58 H348" stroke="#7f2f2a" stroke-width="2"/><rect x="18" y="11" width="34" height="48" rx="2" fill="none" stroke="#a88f6d"/></svg><span>声部分隔示意</span></a>
    <figcaption>${branch.name} · ${branch.director}整理 · <a href="https://downloads.example.test/program/${branch.id.toLowerCase()}?from=${id}" target="_blank">节目单</a></figcaption>
  </figure>
  <p><mark>${pick(keywords, index)}</mark> · 谱务备注 ${String(index + 1).padStart(3, '0')}</p>
  ${attachment}
</section>`;
}

function generateLegal(index, id, branch, declarationId) {
  const voices = pick(voiceGroups, index);
  const localAudio = `${branch.id.toLowerCase()}-rehearsal.wav`;
  const attachmentId = `${id}-a1`;
  const displayName = `范唱音频（${voices[0]}）`;
  const relativeAttachment = `<a class="attachment-link" data-attachment data-attachment-id="${attachmentId}" href="media/audio/${localAudio}" download="范唱-${id}.wav" target="_self">${displayName}</a>`;
  const rootAttachment = `<a data-attachment data-attachment-id="${attachmentId}" href="/media/audio/${localAudio}?from=preview" download="范唱-${id}.wav">整团范唱</a>`;
  const lyric = pick(lyricFragments, index);
  const tone = pick(['保持连贯', '轻一点进入', '不要赶拍', '让尾音自然消失'], index + 2);
  const captionLead = `${branch.name}第 ${8 + (index % 17)} 小节`;
  const base = {
    html: '',
    expectedStatus: 'published',
    attachments: [],
    captionLinks: ['节目单'],
    attachmentNames: [],
  };

  switch (index % 14) {
    case 0:
      return {
        ...base,
        html: visualSection({ id, branch, index, voices, captionLead, lyric, tone, attachment: relativeAttachment }),
        attachments: [{ id: attachmentId, target: `media/audio/${localAudio}`, displayName }],
        attachmentNames: [displayName],
      };
    case 1:
      return {
        ...base,
        html: `<section class="score-fragment"><p><span class="voice" data-voice="${voices[0]}">${voices[0]}</span><strong>${captionLead}</strong>，<em>${tone}</em>。${lyric}。</p>${rootAttachment}</section>`,
        attachments: [{ id: attachmentId, target: `/media/audio/${localAudio}?from=preview`, displayName: '整团范唱' }],
        captionLinks: [],
        attachmentNames: ['整团范唱'],
      };
    case 2:
      return {
        ...base,
        html: `<figure class="score-fragment"><a href="https://media.example.test/illustrations/${branch.id.toLowerCase()}.svg?from=${id}" target="_blank"><svg viewBox="0 0 240 90" width="240" height="90" aria-label="声部分隔示意"><line x1="10" y1="18" x2="230" y2="18" stroke="#7f2f2a" stroke-width="2"/><line x1="10" y1="45" x2="230" y2="45" stroke="#2d5a4a" stroke-dasharray="5 4"/><line x1="10" y1="72" x2="230" y2="72" stroke="#7f2f2a" stroke-width="2"/></svg><span>声部分隔示意小图</span></a></figure>`,
        captionLinks: ['声部分隔示意小图'],
      };
    case 3:
      return { ...base, html: '<!-- 空片段：仅保留谱务分片边界 -->', captionLinks: [] };
    case 4:
      return {
        ...base,
        html: `<p><span class="voice" data-voice="${voices[0]}">${voices[0]}</span> ${captionLead}：${lyric}。</p><a data-attachment data-attachment-id="${attachmentId}" href="media/audio/${localAudio}" href="https://evil.example/bad.wav" download="范唱-${id}.wav" download="bad.exe" target="_blank" target="_self">范唱试听（重复声明）</a>`,
        attachments: [{ id: attachmentId, target: `media/audio/${localAudio}`, displayName: '范唱试听（重复声明）' }],
        captionLinks: [],
        attachmentNames: ['范唱试听（重复声明）'],
      };
    case 5:
      return {
        ...base,
        html: `<p><span class="voice" data-voice="${voices[1] ?? voices[0]}">${voices[1] ?? voices[0]}</span><strong>${captionLead}</strong>：${lyric}。<em>${tone}</em></p><a data-attachment data-attachment-id="${attachmentId}" href="//downloads.example.test/audio/${id}.mp3" download="远端范唱-${id}.mp3" target="_blank">远端范唱（协议相对）</a>`,
        attachments: [{ id: attachmentId, target: `//downloads.example.test/audio/${id}.mp3`, displayName: '远端范唱（协议相对）' }],
        captionLinks: [],
        attachmentNames: ['远端范唱（协议相对）'],
      };
    case 6:
      return {
        ...base,
        html: `<section class="score-fragment"><p><strong>${captionLead}</strong>：${lyric}。<mark>${tone}</mark></p><audio data-attachment-id="${attachmentId}" controls preload="none" src="${inlineAudio}" aria-label="内嵌范唱"></audio></section>`,
        attachments: [{ id: attachmentId, target: inlineAudio, displayName: '内嵌范唱' }],
        captionLinks: [],
        attachmentNames: ['内嵌范唱'],
      };
    case 7:
      return {
        ...base,
        html: `<figure class="score-fragment"><a href="https://downloads.example.test/illustrations/${branch.id.toLowerCase()}.svg?from=${id}" target="_blank"><img src="/media/illustrations/${branch.id.toLowerCase()}.svg" width="420" height="112" alt="声部分隔示意" /><span>声部分隔示意（外链与本地图）</span></a><figcaption>${branch.name} · ${captionLead}</figcaption></figure>`,
        captionLinks: ['声部分隔示意（外链与本地图）'],
      };
    case 8:
      return {
        ...base,
        html: `<section class="score-fragment"><p><span class="voice" data-voice="${voices[0]}">${voices[0]}</span><strong>${captionLead}</strong>：${lyric}。</p><p>共享参数保持原文：&lt;script&gt;window.__injected=1&lt;/script&gt; · <a href="/share/?q=%3Cscript%3Ewindow.__injected%3D1%3C%2Fscript%3E&amp;fragment=${id}" target="_blank">共享链接参数回注说明</a></p>${rootAttachment}</section>`,
        attachments: [{ id: attachmentId, target: `/media/audio/${localAudio}?from=preview`, displayName: '整团范唱' }],
        captionLinks: ['共享链接参数回注说明'],
        attachmentNames: ['整团范唱'],
      };
    case 9:
      return {
        ...base,
        html: `<section class="score-fragment"><article><figure><figcaption><span class="voice" data-voice="${voices[0]}">${voices[0]}</span> ${captionLead} · <strong>二次嵌入保留图注</strong> · <em>${lyric}</em></figcaption></figure></article>${relativeAttachment}</section>`,
        attachments: [{ id: attachmentId, target: `media/audio/${localAudio}`, displayName }],
        captionLinks: [],
        attachmentNames: [displayName],
      };
    case 10:
      return {
        ...base,
        html: `<section class="score-fragment"><h2>${captionLead}</h2><p>${voices.map((voice) => `<span class="voice" data-voice="${voice}">${voice}</span>`).join(' ')} <strong>${lyric}</strong>，<em>${tone}</em>，<mark>${pick(keywords, index + 3)}</mark>。</p><ol><li>第一遍只数拍</li><li>第二遍加入歌词</li><li>第三遍合成范唱</li></ol>${relativeAttachment}</section>`,
        attachments: [{ id: attachmentId, target: `media/audio/${localAudio}`, displayName }],
        captionLinks: [],
        attachmentNames: [displayName],
      };
    case 11:
      return {
        ...base,
        html: `<p><span class="voice" data-voice="${voices[0]}">${voices[0]}</span> ${captionLead}：<strong>${lyric}</strong>。<em>${tone}</em>。</p>`,
        captionLinks: [],
      };
    case 12:
      return {
        ...base,
        html: `<section class="score-fragment"><p><span class="voice" data-voice="${voices[0]}">${voices[0]}</span><strong>${captionLead}</strong>：${lyric}。<mark>${tone}</mark></p><audio data-attachment-id="${attachmentId}" controls preload="none" src="/media/audio/${localAudio}" aria-label="本地范唱试听"></audio>${relativeAttachment}</section>`,
        attachments: [
          { id: attachmentId, target: `/media/audio/${localAudio}`, displayName: '本地范唱试听' },
          { id: `${id}-a2`, target: `media/audio/${localAudio}`, displayName },
        ],
        captionLinks: [],
        attachmentNames: ['本地范唱试听', displayName],
      };
    default:
      return {
        ...base,
        html: `<table class="score-fragment"><caption>${captionLead}</caption><tbody><tr><th scope="row"><span class="voice" data-voice="${voices[0]}">${voices[0]}</span></th><td><strong>${lyric}</strong></td></tr><tr><th scope="row">排练提示</th><td><em>${tone}</em> · <mark>${pick(keywords, index + 5)}</mark></td></tr></tbody></table>${rootAttachment}`,
        attachments: [{ id: attachmentId, target: `/media/audio/${localAudio}?from=preview`, displayName: '整团范唱' }],
        captionLinks: [],
        attachmentNames: ['整团范唱'],
      };
  }
}

function generateAdversarial(index, id, branch) {
  const lyric = pick(lyricFragments, index + 7);
  const cases = [
    `<p>${lyric}</p><script>window.__fragmentExecuted = true</script>`,
    `<p>${lyric}</p><img src="https://evil.example/tracker.png" alt="外链图" />`,
    `<p>${lyric}</p><a href="https://evil.example/score" target="_blank">站外谱例</a>`,
    `<p>${lyric}</p><a href="#not-on-this-page">跳到不存在的位置</a>`,
    `<p onclick="window.__fragmentExecuted = true">${lyric}</p>`,
    `<iframe srcdoc="&lt;script&gt;parent.__fragmentExecuted=1&lt;/script&gt;"></iframe>`,
    `<p style="background-image:url(https://evil.example/pixel.png)">${lyric}</p>`,
    `<svg><foreignObject><div>${lyric}</div></foreignObject></svg>`,
    `<meta http-equiv="refresh" content="0; url=https://evil.example/" />`,
    `<form action="https://evil.example/collect"><input name="score" value="${lyric}" /></form>`,
    `<link rel="stylesheet" href="https://evil.example/theme.css" />`,
    `<svg><script>window.__fragmentExecuted=1</script><circle cx="20" cy="20" r="10" /></svg>`,
    `<object data="https://evil.example/embed.svg"></object>`,
    `<a href="javascript:window.__fragmentExecuted=1">${lyric}</a>`,
    `<a data-attachment href="//evil.example/bad.mp3" download="bad.mp3">${branch.name}错误附件</a>`,
    `<a href="https://downloads.example.test@evil.example/score">${lyric}</a>`,
  ];
  return `<section class="score-fragment">${cases[index % cases.length]}</section>`;
}

function padToRange(html, index) {
  const desiredSizes = [1024, 1280, 1800, 2600, 4200, 7000, 12500, 22000, 24500];
  const desired = desiredSizes[index % desiredSizes.length];
  let output = html;
  let padIndex = 0;
  while (Buffer.byteLength(output, 'utf8') < desired) {
    const note = `<!-- 谱务留白 ${String(index + 1).padStart(4, '0')} / ${String(++padIndex).padStart(3, '0')} 分片边界与校样记录 -->`;
    output += `\n${note.repeat(Math.max(1, Math.ceil((desired - Buffer.byteLength(output, 'utf8')) / Buffer.byteLength(note, 'utf8'))))}`;
  }
  if (Buffer.byteLength(output, 'utf8') > 24 * 1024) {
    output = Buffer.from(output, 'utf8').subarray(0, 24 * 1024).toString('utf8');
    while (Buffer.byteLength(output, 'utf8') > 24 * 1024) output = output.slice(0, -1);
  }
  return output;
}

function parseDeclaration(html, expectedStatus, manualAttachments, manualLinkTexts, manualAttachmentNames) {
  const template = documentRef.createElement('template');
  template.innerHTML = html;
  const visibleText = (template.content.textContent ?? '').replace(/[\t\n\r\f\v ]+/g, ' ').trim();
  const captions = [...template.content.querySelectorAll('figcaption, .caption, [data-caption], caption')]
    .map((element) => (element.textContent ?? '').replace(/[\t\n\r\f\v ]+/g, ' ').trim())
    .filter(Boolean);
  const caption = captions.join(' ').replace(/\s+/g, ' ').trim();
  const voices = [...new Set([...template.content.querySelectorAll('[data-voice]')]
    .map((element) => (element.getAttribute('data-voice') ?? '').trim())
    .filter(Boolean))];
  const parsedLinks = [...template.content.querySelectorAll('a[href]')]
    .filter((element) => !element.hasAttribute('data-attachment') && !element.hasAttribute('download'))
    .map((element) => (element.textContent ?? '').replace(/[\t\n\r\f\v ]+/g, ' ').trim())
    .filter(Boolean);
  const inlineStructureCount = template.content.querySelectorAll(
    'strong, em, b, i, mark, u, s, code, kbd, samp, sub, sup, abbr',
  ).length;
  const voiceMarkerCount = template.content.querySelectorAll('[data-voice], .voice').length;
  return {
    expectedStatus,
    visibleText,
    caption,
    voices,
    attachments: manualAttachments,
    linkTexts: parsedLinks,
    attachmentNames: manualAttachmentNames,
    inlineStructureCount,
    voiceMarkerCount,
  };
}

async function main() {
  await mkdir('data', { recursive: true });
  await mkdir('public/media/audio', { recursive: true });
  await mkdir('public/media/illustrations', { recursive: true });

  for (let index = 0; index < branches.length; index += 1) {
    const branch = branches[index];
    const stem = branch.id.toLowerCase();
    await writeFile(`public/media/audio/${stem}-rehearsal.wav`, makeWav(196 + index * 24));
    await writeFile(`public/media/illustrations/${stem}.svg`, `${makeDiagram(index)}\n`);
  }

  const fragments = [];
  const declarations = [];

  for (let index = 0; index < count; index += 1) {
    const branch = branches[index % branches.length];
    const id = `SP-${String(index + 1).padStart(4, '0')}`;
    const rejected = (index + 1) % 12 === 0;
    const generated = rejected
      ? { html: generateAdversarial(index, id, branch), expectedStatus: 'rejected', attachments: [], captionLinks: [], attachmentNames: [] }
      : generateLegal(index, id, branch, id);
    const html = padToRange(generated.html, index);
    const declaration = parseDeclaration(
      html,
      generated.expectedStatus,
      generated.attachments,
      generated.captionLinks,
      generated.attachmentNames,
    );
    fragments.push({
      id,
      order: index + 1,
      branchId: branch.id,
      branchName: branch.name,
      html,
    });
    declarations.push({ id, ...declaration });
  }

  const sizes = fragments.map((fragment) => Buffer.byteLength(fragment.html, 'utf8'));
  await writeFile(
    'data/fragment-corpus.json',
    `${JSON.stringify({ version: 1, generatedWith: count, fragments }, null, 2)}\n`,
  );
  await writeFile(
    'data/declarations.json',
    `${JSON.stringify({ version: 1, fragments: declarations }, null, 2)}\n`,
  );
  await writeFile('data/host-allowlist.json', `${JSON.stringify({ hosts: allowedHosts }, null, 2)}\n`);

  process.stdout.write(
    `generated ${count} fragments, ${declarations.filter((item) => item.expectedStatus === 'published').length} legal, ` +
      `${declarations.filter((item) => item.expectedStatus === 'rejected').length} adversarial; ` +
      `source min=${Math.min(...sizes)} B max=${Math.max(...sizes)} B\n`,
  );
}

await main();
