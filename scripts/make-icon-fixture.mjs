// 生成 32x32 的有效 PNG 图标夹具（绿底白色定位点），供 Playwright 路由
// 对“白名单主机图标请求”做本地兑现，验证白名单图标在真实浏览器中确实完成加载渲染。
import { deflateSync } from 'node:zlib';
import { writeFileSync, mkdirSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const W = 32;
const H = 32;
const rgba = Buffer.alloc(W * H * 4);
for (let y = 0; y < H; y += 1) {
  for (let x = 0; x < W; x += 1) {
    const dx = x - 16;
    const dy = y - 15;
    const inPin = (dx * dx + dy * dy) <= 100 && y >= 4 && y <= 27;
    const inHole = (dx * dx + (y - 13) * (y - 13)) <= 16;
    const i = (y * W + x) * 4;
    if (inPin && !inHole) {
      rgba[i] = 255; rgba[i + 1] = 255; rgba[i + 2] = 255; rgba[i + 3] = 255;
    } else {
      rgba[i] = 47; rgba[i + 1] = 107; rgba[i + 2] = 79; rgba[i + 3] = 255;
    }
  }
}
const stride = W * 4;
const raw = Buffer.alloc((stride + 1) * H);
for (let y = 0; y < H; y += 1) {
  raw[y * (stride + 1)] = 0;
  rgba.copy(raw, y * (stride + 1) + 1, y * stride, (y + 1) * stride);
}
const crcTable = (() => {
  const table = new Uint32Array(256);
  for (let n = 0; n < 256; n += 1) {
    let c = n;
    for (let k = 0; k < 8; k += 1) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    table[n] = c >>> 0;
  }
  return table;
})();
function crc32(buf) {
  let c = 0xffffffff;
  for (const byte of buf) c = crcTable[(c ^ byte) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}
function chunk(type, data) {
  const typeBuf = Buffer.from(type, 'ascii');
  const length = Buffer.alloc(4);
  length.writeUInt32BE(data.length);
  const crc = Buffer.alloc(4);
  crc.writeUInt32BE(crc32(Buffer.concat([typeBuf, data])));
  return Buffer.concat([length, typeBuf, data, crc]);
}
const signature = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
const ihdr = Buffer.alloc(13);
ihdr.writeUInt32BE(W, 0);
ihdr.writeUInt32BE(H, 4);
ihdr[8] = 8;
ihdr[9] = 6;
const idat = deflateSync(raw);
const png = Buffer.concat([
  signature,
  chunk('IHDR', ihdr),
  chunk('IDAT', idat),
  chunk('IEND', Buffer.alloc(0)),
]);
mkdirSync(resolve(root, 'e2e/fixtures'), { recursive: true });
writeFileSync(resolve(root, 'e2e/fixtures/icon-ok.png'), png);
console.log(`wrote e2e/fixtures/icon-ok.png (${png.length} bytes)`);
