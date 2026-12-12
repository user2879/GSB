import assert from 'node:assert/strict';
import { existsSync } from 'node:fs';
import { readFile, stat } from 'node:fs/promises';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const sourcePath = path.join(root, 'data', 'volumes.source.json');
const publicDataPath = path.join(root, 'public', 'data');
const distPath = path.join(root, 'dist');

const sourcePayload = JSON.parse(await readFile(sourcePath, 'utf8'));
const sourceVolumes = sourcePayload.volumes;
const index = JSON.parse(await readFile(path.join(publicDataPath, 'index.json'), 'utf8'));
const sheetPayloads = new Map();
for (const sheet of index.sheets) {
  const file = path.join(publicDataPath, 'sheets', path.basename(sheet.file));
  sheetPayloads.set(sheet.sheetNumber, JSON.parse(await readFile(file, 'utf8')));
}
const publicVolumes = [...sheetPayloads.values()].flatMap((sheet) => sheet.volumes);
const sourceByKey = new Map(sourceVolumes.map((volume) => [
  `${volume.sheetNumber}\u0000${volume.volumeNumber}\u0000${volume.title}`,
  volume,
]));

test('source volume scale and boundary features are covered', () => {
  assert.ok(sourceVolumes.length >= 300 && sourceVolumes.length <= 900);
  assert.ok(sourceVolumes.some((volume) => volume.description.length === 0));
  assert.ok(sourceVolumes.some((volume) => volume.description.length >= 40 && volume.description.length <= 600));
  assert.ok(sourceVolumes.some((volume) => {
    const refs = volume.thumbnails.map((thumbnail) => thumbnail.sourcePath);
    return new Set(refs).size < refs.length;
  }));
  assert.ok(sourceVolumes.some((volume) => volume.thumbnails.some((thumbnail) => thumbnail.expectedState === 'missing')));
  assert.ok(sourceVolumes.every((volume) => volume.thumbnails.length >= 0 && volume.thumbnails.length <= 4));
});

test('public volumes preserve sheet, title, era, and text ownership', () => {
  assert.equal(publicVolumes.length, sourceVolumes.length);
  assert.equal(index.volumeCount, publicVolumes.length);
  assert.equal(index.order.length, publicVolumes.length);
  assert.equal(new Set(publicVolumes.map((volume) => volume.id)).size, publicVolumes.length);
  for (const volume of publicVolumes) {
    const source = sourceByKey.get(`${volume.sheetNumber}\u0000${volume.volumeNumber}\u0000${volume.title}`);
    assert.ok(source, `missing source owner for ${volume.id}`);
    assert.equal(volume.era, source.era);
    assert.equal(volume.description, source.description);
    assert.equal(volume.thumbnails.length, source.thumbnails.length);
    assert.ok(volume.thumbnails.every((thumbnail) => thumbnail.id.startsWith(`${volume.id}-t`)));
  }
});

test('present thumbnails resolve to public files inside the size contract', async () => {
  let present = 0;
  let missing = 0;
  let duplicateReferences = 0;
  for (const volume of publicVolumes) {
    const refs = volume.thumbnails.map((thumbnail) => thumbnail.src ?? thumbnail.id);
    duplicateReferences += refs.length - new Set(refs).size;
    for (const thumbnail of volume.thumbnails) {
      if (thumbnail.missing) {
        missing += 1;
        assert.equal(thumbnail.src, null);
        continue;
      }
      present += 1;
      assert.match(thumbnail.src, /^\.\/thumbs\/[a-f0-9]{24}\.(?:svg|png|jpe?g|webp|avif)$/);
      const publicFile = path.join(root, 'public', thumbnail.src.replace(/^\.\//, ''));
      assert.ok(existsSync(publicFile), `missing public thumbnail ${thumbnail.src}`);
      const details = await stat(publicFile);
      assert.ok(details.size >= 20 * 1024 && details.size <= 600 * 1024, `${publicFile} is ${details.size} bytes`);
    }
  }
  assert.ok(present > 0);
  assert.ok(missing > 0);
  assert.ok(duplicateReferences > 0);
});

test('internal source and debug material never enter generated public data', () => {
  const publicText = JSON.stringify([...sheetPayloads.values()]);
  assert.doesNotMatch(publicText, /INTERNAL_|digitization-notes|\/home\/|10\.42\.0\.17|source-directory-index|\.map/i);
  assert.equal(existsSync(path.join(publicDataPath, 'debug')), false);
  assert.equal(existsSync(path.join(publicDataPath, 'internal')), false);
  assert.equal(existsSync(path.join(distPath, 'data', 'debug')), false);
  assert.equal(existsSync(path.join(distPath, 'data', 'internal')), false);
  assert.equal(existsSync(path.join(distPath, 'data', 'volumes.source.json')), false);
  assert.equal(existsSync(path.join(distPath, 'data', 'release-scope.json')), false);
});
