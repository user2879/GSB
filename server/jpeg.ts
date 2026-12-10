import { createHash } from 'node:crypto';

const SOI = Buffer.from([0xff, 0xd8]);
const EOI = Buffer.from([0xff, 0xd9]);

function comSegment(payload: Buffer): Buffer {
  const length = payload.length + 2;
  const header = Buffer.from([0xff, 0xfe, (length >> 8) & 0xff, length & 0xff]);
  return Buffer.concat([header, payload]);
}

function dqtSegment(): Buffer {
  const body = [0x00];
  for (let i = 0; i < 64; i += 1) body.push(24 + (i % 17));
  const length = body.length + 2;
  return Buffer.from([
    0xff,
    0xdb,
    (length >> 8) & 0xff,
    length & 0xff,
    ...body,
  ]);
}

function sofnSegment(height: number, width: number): Buffer {
  const body = [0x08, (height >> 8) & 0xff, height & 0xff, (width >> 8) & 0xff, width & 0xff, 0x01, 0x01, 0x11, 0x00];
  const length = body.length + 2;
  return Buffer.from([0xff, 0xc0, (length >> 8) & 0xff, length & 0xff, ...body]);
}

function dhtSegment(): Buffer {
  const counts = new Array(16).fill(0);
  counts[0] = 1;
  const body = [0x00, ...counts, 0x00];
  const length = body.length + 2;
  return Buffer.from([0xff, 0xc4, (length >> 8) & 0xff, length & 0xff, ...body]);
}

function sosSegment(): Buffer {
  return Buffer.from([
    0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3f, 0x00,
  ]);
}

function entropyBytes(seed: number, count: number): Buffer {
  const buffer = Buffer.alloc(count);
  let state = (seed * 2654435761) >>> 0 || 1;
  for (let i = 0; i < count; i += 1) {
    state = (Math.imul(state ^ (state >>> 15), 1 | (state + 1))) >>> 0;
    state ^= (state << 13) >>> 0;
    buffer[i] = 0x80 | (state & 0x7f);
  }
  return buffer;
}

export interface JpegOptions {
  width: number;
  height: number;
  seed: number;
  targetBytes: number;
}

export function makeJpeg(options: JpegOptions): { buffer: Buffer; imageId: string } {
  const head = Buffer.concat([
    SOI,
    comSegment(Buffer.from(`manuscript-page-seed-${options.seed}`)),
    dqtSegment(),
    sofnSegment(options.height, options.width),
    dhtSegment(),
    sosSegment(),
  ]);
  const base = Buffer.concat([head, entropyBytes(options.seed, 256), EOI]);
  if (base.length >= options.targetBytes) {
    const imageId = createHash('sha1').update(base).digest('hex').slice(0, 16);
    return { buffer: base, imageId };
  }
  const paddingNeeded = options.targetBytes - base.length - 4;
  const filler = Buffer.alloc(Math.max(0, paddingNeeded), 0x5a);
  const padded = Buffer.concat([SOI, comSegment(filler), base.subarray(2)]);
  const imageId = createHash('sha1').update(padded).digest('hex').slice(0, 16);
  return { buffer: padded, imageId };
}
