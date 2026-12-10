import { mkdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = join(dirname(fileURLToPath(import.meta.url)), '..');
const catalog = JSON.parse(readFileSync(join(root, 'catalog/species.json'), 'utf8'));
const manifest = JSON.parse(readFileSync(join(root, 'catalog/cache-manifest.json'), 'utf8'));
const errors = [];
const imageResources = manifest.resources.filter((resource) => resource.kind === 'image');
const byPath = new Map(imageResources.map((resource) => [resource.path, resource]));
const ids = new Set();

if (catalog.species.length < 300 || catalog.species.length > 900) errors.push('物种条数不在 300–900');
if (!catalog.keySchema.some((key) => key.singleton && key.options.length === 1)) errors.push('缺少单一取值识别键');
if (!catalog.species.some((species) => species.image === null)) errors.push('缺少无图物种');
if (!imageResources.some((resource) => resource.speciesIds.length > 1)) errors.push('缺少共享图片');

for (const species of catalog.species) {
  if (ids.has(species.id)) errors.push(`重复编号 ${species.id}`);
  ids.add(species.id);
  for (const key of catalog.keySchema) {
    if (!key.options.includes(species.keys[key.id])) errors.push(`${species.id} 的 ${key.id} 取值不在分类中`);
  }
  if (species.image) {
    const resource = byPath.get(species.image.path);
    if (!resource) errors.push(`${species.id} 引用了清单外图片`);
    else {
      if (resource.version !== species.image.version) errors.push(`${species.id} 图片版本不一致`);
      if (!resource.speciesIds.includes(species.id)) errors.push(`${species.id} 未在清单声明引用`);
    }
  }
}

let totalBytes = statSync(join(root, 'catalog/species.json')).size + statSync(join(root, 'catalog/cache-manifest.json')).size;
for (const resource of imageResources) {
  const file = join(root, 'catalog', resource.path);
  const bytes = statSync(file).size;
  totalBytes += bytes;
  if (bytes < 80 * 1024 || bytes > 1.2 * 1024 * 1024) errors.push(`${resource.path} 体积越界：${bytes}`);
  if (bytes !== resource.bytes) errors.push(`${resource.path} 清单字节数不一致`);
}
if (totalBytes > 60 * 1024 * 1024) errors.push(`资料合计超过 60 MiB：${totalBytes}`);

const singletonKeys = catalog.keySchema.filter((key) => key.singleton).map((key) => ({
  id: key.id,
  label: key.label,
  value: key.options[0],
  count: catalog.species.filter((species) => species.keys[key.id] === key.options[0]).length,
}));
const report = {
  ok: errors.length === 0,
  catalogDir: join(root, 'catalog'),
  speciesCount: catalog.species.length,
  noImageCount: catalog.species.filter((species) => species.image === null).length,
  keyCount: catalog.keySchema.length,
  singletonKeys,
  imageResourceCount: imageResources.length,
  sharedImageResourceCount: imageResources.filter((resource) => resource.speciesIds.length > 1).length,
  catalogBytes: totalBytes,
  catalogMiB: Number((totalBytes / 1048576).toFixed(3)),
  errors,
  warnings: [],
};
mkdirSync(join(root, 'artifacts'), { recursive: true });
writeFileSync(join(root, 'artifacts/catalog-validation.json'), JSON.stringify(report, null, 2));

if (errors.length) {
  console.error(errors.slice(0, 20).join('\n'));
  process.exitCode = 1;
} else {
  console.log(`资料校验通过：${catalog.species.length} 条，${imageResources.length} 份图片，${catalog.species.filter((species) => species.image === null).length} 条无图，合计 ${(totalBytes / 1048576).toFixed(2)} MiB。`);
}
