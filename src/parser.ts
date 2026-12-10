import type {
  Phrase,
  PhraseSegmentFile,
  ProgressPosition,
  ScoreMeasure,
} from './types';

interface PhraseHeader {
  raw: string;
  id?: string;
  title?: string;
  startMarker?: string;
  endMarker?: string;
  startMeasure?: number;
  endMeasure?: number;
}

interface LogicalLine {
  text: string;
  forceBreak: boolean;
}

interface WorkingPhrase {
  header: PhraseHeader | null;
  lines: string[];
  explicitStart: string | null;
  explicitEnd: string | null;
  baseMeasure: number;
  previousPhraseEnd: number;
  tieOpen: boolean;
  tieFromPrevious: boolean;
}

const MEASURE_PATTERN = /(?:\[(\d{1,6})\]|【(\d{1,6})】|\((\d{1,6})\)|第\s*(\d{1,6})\s*小节|\bm(?:measure)?\.?\s*(\d{1,6})(?!\d)|(?:^|\n)\s*(\d{1,6})[.)、]\s|(?:^|[\s|])\|(\d{1,6})\|)/gimu;
const MEASURE_ONCE = new RegExp(MEASURE_PATTERN.source, MEASURE_PATTERN.flags.replace('g', ''));

const PHRASE_HEADER = /^\s*(?:#{1,6}\s*)?[\[【(（]?\s*(?:@@phrase\b|(?:乐句|樂句|phrase|section|part)\b|第\s*\d+\s*[句段]\b|(?:乐句|樂句)\s*[A-Za-z0-9\u4e00-\u9fff._-]*\s*[:：·|—-])/iu;
const INLINE_PHRASE_MARKER = /@@phrase\b|【\s*(?:乐句|樂句|phrase|section)[^】]*】|\[\s*(?:乐句|樂句|phrase|section)[^\]]*\]|第\s*\d+\s*[句段]/giu;
const MARKDOWN_HEADER = /^\s*#{1,6}\s+\S/u;
const SEPARATOR = /^\s*(?:[-=*_~]{3,}|[※◆◇●○]{2,})\s*$/u;
const START_LINE = /^\s*(?:[\[{（(]\s*(?:起|开始|start)\s*[\]}）)]|(?:起|开始|start)\s*[:：])\s*(.*)$/iu;
const END_LINE = /^\s*(?:[\[{（(]\s*(?:止|结束|end)\s*[\]}）)]|(?:止|结束|end)\s*[:：])\s*(.*)$/iu;

const TIE_ENDING = /(?:[~～⌒‿_]|[-–—\\/])\s*$/u;
const TIE_LEADING = /^\s*(?:[~～⌒‿_]|(?:[-–—\\/]\s*){1,2})/u;
const VOICE_PREFIX = /^\s*(?:(?:S|A|T|B|C|V|P|声部|音部|旋律|和声|低音|中音|高音)\s*[0-9一二三四五六七八九十①-⑩]*\s*[:：|]|(?:voice|part)\s*[0-9]+\s*[:：|])/iu;
const VOICE_INLINE = /(?:\]|】|^|\s)((?:S|A|T|B|C|V|P|声部|音部|旋律|和声|低音|中音|高音)\s*[0-9一二三四五六七八九十①-⑩]*\s*[:：].*)$/iu;
const LONG_LINE_LIMIT = 24 * 1024;
const LONG_LINE_TARGET = 12 * 1024;

export const MAX_AUTO_MEASURES_PER_LONG_LINE = 32;

function asRecord(value: unknown): Record<string, unknown> | null {
  return value !== null && typeof value === 'object' && !Array.isArray(value)
    ? value as Record<string, unknown>
    : null;
}

function firstString(record: Record<string, unknown>, keys: string[]): string | undefined {
  for (const key of keys) {
    const value = record[key];
    if (typeof value === 'string' && value.trim()) return value;
    if (typeof value === 'number' && Number.isFinite(value)) return String(value);
  }
  return undefined;
}

function firstNumber(record: Record<string, unknown>, keys: string[]): number | undefined {
  for (const key of keys) {
    const value = record[key];
    const number = typeof value === 'number' ? value : Number(value);
    if (Number.isFinite(number)) return Math.trunc(number);
  }
  return undefined;
}

function normalizeId(value: string): string {
  return value.trim().replace(/\s+/gu, '-').slice(0, 100);
}

export function stablePhraseId(title: string, startMeasure: number, endMeasure: number): string {
  const source = `${title}\u0000${startMeasure}\u0000${endMeasure}`;
  let hash = 0x811c9dc5;
  for (let index = 0; index < source.length; index += 1) {
    hash ^= source.charCodeAt(index);
    hash = Math.imul(hash, 0x01000193);
  }
  return `phrase-${(hash >>> 0).toString(36)}`;
}

function stripDecoration(value: string): string {
  return value
    .trim()
    .replace(/^#{1,6}\s*/u, '')
    .replace(/^[\[【(（]\s*/u, '')
    .replace(/\s*[\]】)）]$/u, '')
    .trim();
}

function parseHeader(raw: string): PhraseHeader | null {
  const trimmed = raw.trim();
  if (!trimmed) return null;
  if (!PHRASE_HEADER.test(trimmed) && !MARKDOWN_HEADER.test(trimmed)) return null;

  let text = stripDecoration(trimmed);
  text = text.replace(/^@@phrase\s*/iu, '');
  const id = firstMatch(trimmed, [
    /(?:^|\s)id\s*[=:：]\s*["']?([^"'\s;|,]+)/iu,
    /@@phrase\s*[\[(]([^\])]+)[\])]/iu,
  ]);
  const titleField = firstMatch(trimmed, [
    /(?:^|\s)title\s*[=:：]\s*["']([^"']+)["']/iu,
    /(?:^|\s)title\s*[=:：]\s*([^;|]+)/iu,
  ]);
  const startMarker = firstMatch(trimmed, [
    /(?:^|\s)(?:start|起)\s*[=:：]\s*["']?([^"';\n|]+)/iu,
  ]);
  const endMarker = firstMatch(trimmed, [
    /(?:^|\s)(?:end|止)\s*[=:：]\s*["']?([^"';\n|]+)/iu,
  ]);
  const range = firstMatch(trimmed, [
    /(?:measures?|小节|bars?)\s*[=:：]?\s*(\d{1,6})\s*(?:[-–—~至到]\s*(\d{1,6}))?/iu,
    /(\d{1,6})\s*[-–—~至到]\s*(\d{1,6})\s*(?:小节|measures?|bars?)/iu,
    /(\d{1,6})\s*[-–—~至到]\s*(\d{1,6})/u,
  ]);
  let startMeasure: number | undefined;
  let endMeasure: number | undefined;
  if (range) {
    const rangeMatch = trimmed.match(/(\d{1,6})\s*(?:[-–—~至到]\s*(\d{1,6}))?/u);
    if (rangeMatch) {
      startMeasure = Number(rangeMatch[1]);
      endMeasure = Number(rangeMatch[2] ?? rangeMatch[1]);
    }
  }

  const explicitLabel = text.match(/^(?:乐句|樂句|phrase|section|part)\s*([A-Za-z0-9\u4e00-\u9fff._-]+)?/iu);
  if (!titleField && explicitLabel?.[1]) {
    const remainder = text.slice(explicitLabel[0].length).replace(/^[\s:：·|—–-]+/u, '').trim();
    if (remainder) text = remainder;
  } else if (titleField) {
    text = titleField;
  } else {
    text = text.replace(/^@@phrase\s*/iu, '').replace(/^[^·|:：—–-]+\s*[·|:：—–-]\s*/u, '').trim() || text;
  }

  if (!text) text = '未命名乐句';
  return { raw: trimmed, id, title: text, startMarker, endMarker, startMeasure, endMeasure };
}

function firstMatch(value: string, patterns: RegExp[]): string | undefined {
  for (const pattern of patterns) {
    const match = value.match(pattern);
    if (match?.[1]?.trim()) return match[1].trim();
    if (match?.[2]?.trim()) return match[2].trim();
  }
  return undefined;
}

function measureNumberFromMatch(match: RegExpMatchArray): number {
  for (let index = 1; index <= 7; index += 1) {
    const value = match[index];
    if (value) {
      const number = Number(value);
      if (Number.isFinite(number)) return number;
    }
  }
  return 0;
}

export function parseMeasures(text: string, fallbackStart = 1, fallbackEnd?: number): ScoreMeasure[] {
  const matches = Array.from(text.matchAll(MEASURE_PATTERN));
  if (matches.length > 0) {
    const measures: ScoreMeasure[] = [];
    for (let index = 0; index < matches.length; index += 1) {
      const match = matches[index];
      const next = matches[index + 1];
      const number = measureNumberFromMatch(match);
      if (number <= 0) continue;
      const start = (match.index ?? 0) + match[0].length;
      const end = next?.index ?? text.length;
      const label = match[0].replace(/^\s+/u, '').replace(/\s+$/u, '');
      measures.push({
        number,
        label,
        text: text.slice(start, end).trim(),
      });
    }
    if (measures.length > 0) return measures;
  }

  const start = Math.max(1, fallbackStart);
  const end = Math.max(start, fallbackEnd ?? start);
  const sourcedLines = text.split(/\r?\n/u);
  const hasVoices = sourcedLines.some((line) => VOICE_PREFIX.test(line));
  if (!hasVoices) {
    const bars = text.split('|').map((part) => part.trim()).filter(Boolean);
    if (bars.length > 1 && bars.length <= 512) {
      return bars.map((part, index) => ({
        number: start + index,
        label: `第${start + index}小节`,
        text: part,
      }));
    }
  }

  return [{
    number: start,
    label: end > start ? `第${start}–${end}小节` : `第${start}小节`,
    text: text.trim(),
  }];
}

function extractVoices(lines: string[]): string[] {
  const voices: string[] = [];
  for (const raw of lines) {
    const line = raw.trim();
    if (!line) continue;
    const inline = line.match(VOICE_INLINE);
    if (inline?.[1]) {
      voices.push(inline[1].trim());
      continue;
    }
    if (VOICE_PREFIX.test(line)) {
      voices.push(line);
      continue;
    }
    if (voices.length > 0) {
      voices[voices.length - 1] += ` ${line}`;
    } else {
      voices.push(line);
    }
  }
  return voices.slice(0, 12);
}

function makePhrase(
  working: WorkingPhrase,
  index: number,
  seenIds: Set<string>,
): Phrase {
  const rawText = working.lines.join('\n').trim();
  const header = working.header;
  const startMarker = header?.startMarker ?? working.explicitStart ?? '';
  const endMarker = header?.endMarker ?? working.explicitEnd ?? '';
  const measures = parseMeasures(
    rawText,
    header?.startMeasure ?? working.baseMeasure,
    header?.endMeasure,
  );
  const firstMeasure = measures[0]?.number ?? header?.startMeasure ?? working.baseMeasure;
  const lastMeasure = measures[measures.length - 1]?.number ?? header?.endMeasure ?? firstMeasure;
  const title = header?.title?.trim() || `乐句 ${index + 1}`;
  const ordinalLabel = `乐句 ${index + 1}`;
  const desiredId = header?.id ? normalizeId(header.id) : stablePhraseId(title, firstMeasure, lastMeasure);
  let id = desiredId;
  if (seenIds.has(id)) {
    let duplicate = 2;
    while (seenIds.has(`${desiredId}-${duplicate}`)) duplicate += 1;
    id = `${desiredId}-${duplicate}`;
  }
  seenIds.add(id);

  return {
    id,
    index,
    ordinalLabel,
    title,
    headline: `${ordinalLabel} · ${title}`,
    startMeasure: firstMeasure,
    endMeasure: lastMeasure,
    startMarker: startMarker || (measures[0]?.label ?? `第${firstMeasure}小节`),
    endMarker: endMarker || (measures[measures.length - 1]?.label ?? `第${lastMeasure}小节`),
    measures,
    text: rawText,
    voices: extractVoices(working.lines),
    hasTie: working.lines.some((line) => TIE_ENDING.test(line)),
    tieFromPrevious: working.tieFromPrevious,
  };
}

function splitLongLine(line: string): LogicalLine[] {
  if (line.length <= LONG_LINE_LIMIT) return [{ text: line, forceBreak: false }];
  const markers = Array.from(line.matchAll(MEASURE_PATTERN));
  if (markers.length > MAX_AUTO_MEASURES_PER_LONG_LINE) {
    const chunks: LogicalLine[] = [];
    for (let start = 0; start < markers.length; start += MAX_AUTO_MEASURES_PER_LONG_LINE) {
      const ending = markers[Math.min(markers.length - 1, start + MAX_AUTO_MEASURES_PER_LONG_LINE - 1)];
      const beginIndex = markers[start].index ?? 0;
      const endIndex = Math.min(
        line.length,
        markers[start + MAX_AUTO_MEASURES_PER_LONG_LINE]?.index ?? (ending.index ?? 0) + ending[0].length,
      );
      chunks.push({ text: line.slice(beginIndex, endIndex), forceBreak: true });
    }
    return chunks;
  }

  const chunks: LogicalLine[] = [];
  let cursor = 0;
  while (cursor < line.length) {
    let end = Math.min(line.length, cursor + LONG_LINE_TARGET);
    if (end < line.length) {
      const whitespace = line.lastIndexOf(' ', end);
      if (whitespace > cursor + LONG_LINE_TARGET / 2) end = whitespace;
    }
    chunks.push({ text: line.slice(cursor, end), forceBreak: true });
    cursor = end;
  }
  return chunks;
}

function splitInlinePhraseMarkers(line: string): string[] {
  const matches = Array.from(line.matchAll(INLINE_PHRASE_MARKER));
  if (matches.length === 0) return [line];
  const coarse: string[] = [];
  let cursor = 0;
  for (const match of matches) {
    const index = match.index ?? 0;
    if (index > cursor) {
      const prefix = line.slice(cursor, index).trim();
      if (prefix) coarse.push(prefix);
    }
    cursor = index;
  }
  const tail = line.slice(cursor).trim();
  if (tail) coarse.push(tail);

  const segments: string[] = [];
  for (const segment of coarse) {
    const measure = segment.match(MEASURE_ONCE);
    if (measure?.index && measure.index > 0 && parseHeader(segment.slice(0, measure.index))) {
      segments.push(segment.slice(0, measure.index).trim(), segment.slice(measure.index).trim());
    } else {
      segments.push(segment);
    }
  }
  return segments.length > 0 ? segments : [line];
}

function logicalLines(text: string): LogicalLine[] {
  const lines = text.split(/\r\n|\n|\r/u);
  const output: LogicalLine[] = [];
  for (const line of lines) {
    for (const segment of splitInlinePhraseMarkers(line)) {
      if (segment.length > LONG_LINE_LIMIT) output.push(...splitLongLine(segment));
      else output.push({ text: segment, forceBreak: false });
    }
  }
  return output;
}

function normalizeJsonPhrase(
  value: unknown,
  index: number,
  seenIds: Set<string>,
): Phrase | null {
  if (typeof value === 'string') {
    const body = value.trim();
    if (!body) return null;
    const measures = parseMeasures(body, 1);
    const startMeasure = measures[0]?.number ?? 1;
    const endMeasure = measures[measures.length - 1]?.number ?? startMeasure;
    const title = `乐句 ${index + 1}`;
    let id = stablePhraseId(title, startMeasure, endMeasure);
    if (seenIds.has(id)) id = `${id}-${index + 1}`;
    seenIds.add(id);
    return {
      id,
      index,
      ordinalLabel: `乐句 ${index + 1}`,
      title,
      headline: `乐句 ${index + 1} · ${title}`,
      startMeasure,
      endMeasure,
      startMarker: measures[0]?.label ?? `第${startMeasure}小节`,
      endMarker: measures[measures.length - 1]?.label ?? `第${endMeasure}小节`,
      measures,
      text: body,
      voices: extractVoices([body]),
      hasTie: TIE_ENDING.test(body),
      tieFromPrevious: false,
    };
  }

  const record = asRecord(value);
  if (!record) return null;
  const body = firstString(record, ['text', 'body', 'content', 'source', 'raw', 'notes'])?.trim();
  if (!body) return null;
  let title = firstString(record, ['title', 'name', 'label'])?.trim() || `乐句 ${index + 1}`;
  const startMeasureField = firstNumber(record, ['startMeasure', 'start_measure', 'startBar', 'from', 'start']);
  const endMeasureField = firstNumber(record, ['endMeasure', 'end_measure', 'endBar', 'to', 'end']);
  const measures = parseMeasures(body, startMeasureField ?? 1, endMeasureField);
  const startMeasure = startMeasureField ?? measures[0]?.number ?? 1;
  const endMeasure = endMeasureField ?? measures[measures.length - 1]?.number ?? startMeasure;
  const desiredId = firstString(record, ['id', 'phraseId', 'phrase_id', 'key']);
  const desiredTitle = title;
  title = desiredTitle;
  let id = desiredId ? normalizeId(desiredId) : stablePhraseId(desiredTitle, startMeasure, endMeasure);
  if (seenIds.has(id)) id = `${id}-${index + 1}`;
  seenIds.add(id);
  const startMarker = firstString(record, ['startMarker', 'start_marker', 'startLabel', 'start_label']);
  const endMarker = firstString(record, ['endMarker', 'end_marker', 'endLabel', 'end_label']);
  return {
    id,
    index,
    ordinalLabel: `乐句 ${index + 1}`,
    title,
    headline: `乐句 ${index + 1} · ${title}`,
    startMeasure,
    endMeasure,
    startMarker: startMarker || (measures[0]?.label ?? `第${startMeasure}小节`),
    endMarker: endMarker || (measures[measures.length - 1]?.label ?? `第${endMeasure}小节`),
    measures,
    text: body,
    voices: extractVoices(body.split(/\r?\n/u)),
    hasTie: TIE_ENDING.test(body),
    tieFromPrevious: Boolean(firstString(record, ['tieFromPrevious', 'tie_from_previous'])),
  };
}

export class IncrementalPhraseParser {
  readonly embeddedProgress: ProgressPosition | null = null;
  private readonly queue: Phrase[] | null = null;
  private readonly delegate: IncrementalPhraseParser | null = null;
  private readonly lines: LogicalLine[] = [];
  private cursor = 0;
  private phraseIndex = 0;
  private readonly seenIds = new Set<string>();
  private pendingHeader: PhraseHeader | null = null;
  private current: WorkingPhrase | null = null;
  private previousPhraseEnd = 0;
  private done = false;

  constructor(text: string) {
    const trimmed = text.trim();
    if (trimmed.startsWith('{') || trimmed.startsWith('[')) {
      try {
        const parsed = JSON.parse(trimmed) as unknown;
        const wrapper = asRecord(parsed);
        if (wrapper) {
          const progressRaw = asRecord(wrapper.progress) ?? asRecord(wrapper.position);
          if (progressRaw) {
            const phraseId = firstString(progressRaw, ['phraseId', 'phrase_id', 'phrase', 'id']);
            const measure = firstNumber(progressRaw, ['measure', 'measureNumber', 'measure_number', 'bar', 'position']);
            if (phraseId && measure !== undefined) {
              this.embeddedProgress = { phraseId: normalizeId(phraseId), measure };
            }
          }
          const embeddedText = firstString(wrapper, ['text', 'score', 'content', 'source']);
          if (embeddedText) {
            this.delegate = new IncrementalPhraseParser(embeddedText);
            return;
          }
          const phraseValues = wrapper.phrases ?? wrapper.segments;
          this.queue = this.normalizeJsonPhrases(phraseValues);
          return;
        }
        this.queue = this.normalizeJsonPhrases(parsed);
        return;
      } catch {
        // Pasted text that merely begins with a brace is treated as plain text.
      }
    }
    this.lines = logicalLines(text);
  }

  private normalizeJsonPhrases(value: unknown): Phrase[] {
    if (!Array.isArray(value)) return [];
    const output: Phrase[] = [];
    for (const item of value) {
      const phrase = normalizeJsonPhrase(item, output.length, this.seenIds);
      if (phrase) output.push(phrase);
    }
    return output;
  }

  get progress(): number {
    if (this.queue) return this.queue.length === 0 ? 1 : this.phraseIndex / this.queue.length;
    if (this.delegate) return this.delegate.progress;
    if (this.lines.length === 0) return 1;
    return Math.min(1, this.cursor / this.lines.length);
  }

  get finished(): boolean {
    if (this.queue) return this.phraseIndex >= this.queue.length;
    if (this.delegate) return this.delegate.finished;
    return this.done;
  }

  next(): Phrase | null {
    if (this.queue) {
      const phrase = this.queue[this.phraseIndex] ?? null;
      if (phrase) this.phraseIndex += 1;
      return phrase;
    }
    if (this.delegate) return this.delegate.next();
    if (this.done) return null;

    while (this.cursor < this.lines.length) {
      const logical = this.lines[this.cursor];
      this.cursor += 1;
      const raw = logical.text;
      const trimmed = raw.trim();

      if (!trimmed) {
        let nextNonBlank = '';
        for (let lookahead = this.cursor; lookahead < this.lines.length; lookahead += 1) {
          if (this.lines[lookahead].text.trim()) {
            nextNonBlank = this.lines[lookahead].text.trim();
            break;
          }
        }
        const tieContinuesAfterBlank = TIE_LEADING.test(nextNonBlank);
        if (this.current && !this.current.tieOpen && !tieContinuesAfterBlank) {
          const phrase = this.finalizeCurrent();
          if (phrase) return phrase;
        }
        continue;
      }

      if (SEPARATOR.test(trimmed)) {
        if (this.current) {
          const phrase = this.finalizeCurrent();
          if (phrase) return phrase;
        }
        continue;
      }

      const header = parseHeader(raw);
      if (header) {
        if (this.current) {
          const phrase = this.finalizeCurrent();
          this.pendingHeader = header;
          if (phrase) return phrase;
        } else {
          this.pendingHeader = header;
        }
        continue;
      }

      if (!this.current) {
        this.current = {
          header: this.pendingHeader,
          lines: [],
          explicitStart: null,
          explicitEnd: null,
          baseMeasure: this.previousPhraseEnd + 1,
          previousPhraseEnd: this.previousPhraseEnd,
          tieOpen: false,
          tieFromPrevious: TIE_LEADING.test(trimmed) && this.previousPhraseEnd > 0,
        };
        this.pendingHeader = null;
      }

      const startMarker = raw.match(START_LINE);
      if (startMarker) this.current.explicitStart = (startMarker[1] || raw).trim();
      const endMarker = raw.match(END_LINE);
      if (endMarker) this.current.explicitEnd = (endMarker[1] || raw).trim();

      this.current.lines.push(raw);
      this.current.tieOpen = TIE_ENDING.test(trimmed) && !END_LINE.test(trimmed);

      if (logical.forceBreak) {
        const phrase = this.finalizeCurrent();
        if (phrase) return phrase;
      }
    }

    this.done = true;
    return this.finalizeCurrent();
  }

  private finalizeCurrent(): Phrase | null {
    const working = this.current;
    this.current = null;
    if (!working || working.lines.every((line) => !line.trim())) return null;
    const phrase = makePhrase(working, this.phraseIndex, this.seenIds);
    this.phraseIndex += 1;
    this.previousPhraseEnd = Math.max(this.previousPhraseEnd, phrase.endMeasure);
    return phrase;
  }
}

export function parsePhrases(text: string): Phrase[] {
  const parser = new IncrementalPhraseParser(text);
  const phrases: Phrase[] = [];
  let phrase = parser.next();
  while (phrase) {
    phrases.push(phrase);
    phrase = parser.next();
  }
  return phrases;
}

export function toSegmentFile(corpus: string, text: string, phrases: Phrase[]): PhraseSegmentFile {
  return {
    corpus,
    byteSize: new TextEncoder().encode(text).byteLength,
    phrases: phrases.map((phrase) => ({
      id: phrase.id,
      title: phrase.title,
      startMeasure: phrase.startMeasure,
      endMeasure: phrase.endMeasure,
      startMarker: phrase.startMarker,
      endMarker: phrase.endMarker,
    })),
  };
}
