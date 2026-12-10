import { readFile } from 'node:fs/promises';
import { join } from 'node:path';

const data = JSON.parse(await readFile(join(process.cwd(), 'public', 'data', 'nursery.json'), 'utf8'));
const failures = [];
const checks = [];

function check(name, condition, detail = '') {
  checks.push({ name, ok: Boolean(condition), detail });
  if (!condition) failures.push(`${name}${detail ? ` — ${detail}` : ''}`);
}

const zones = new Map(data.zones.map((zone) => [zone.id, zone]));
const ponds = new Map(data.ponds.map((pond) => [pond.id, pond]));
const periods = new Map(data.periods.map((period) => [period.id, period]));
const stages = new Map(data.stages.map((stage) => [stage.code, stage]));
const sampleMap = new Map(data.samples.map((sample) => [`${sample.pondId}\0${sample.periodId}`, sample]));

check('池数在 40 至 90 之间', data.ponds.length >= 40 && data.ponds.length <= 90, String(data.ponds.length));
check('时段数在 4 至 8 之间', data.periods.length >= 4 && data.periods.length <= 8, String(data.periods.length));
check('存在只有单一池的池区', data.zones.some((zone) => zone.pondIds.length === 1));
check('每个池都有对应池区', data.ponds.every((pond) => zones.has(pond.zoneId) && zones.get(pond.zoneId).pondIds.includes(pond.id)));
check('池区引用的池都存在', data.zones.every((zone) => zone.pondIds.every((id) => ponds.has(id))));
check('每个池每个时段都有样本记录', data.ponds.every((pond) => data.periods.every((period) => sampleMap.has(`${pond.id}\0${period.id}`))));

let minLength = Infinity;
let maxLength = 0;
let onePeriodPondFound = false;
let nullPeriodFound = false;
let constantPeriodFound = false;
let partialGapFound = false;
let missingStageFound = false;

for (const pond of data.ponds) {
  if (!stages.has(pond.stageCode) || !stages.get(pond.stageCode).image) missingStageFound = true;
  let collectedPeriods = 0;
  for (const period of data.periods) {
    const sample = sampleMap.get(`${pond.id}\0${period.id}`);
    const length = sample.values.length;
    minLength = Math.min(minLength, length);
    maxLength = Math.max(maxLength, length);
    const valid = sample.values.filter((value) => typeof value === 'number');
    if (sample.collected) collectedPeriods += 1;
    if (valid.length === 0) nullPeriodFound = true;
    if (sample.collected && valid.length > 0 && valid.length < length) partialGapFound = true;
    let longestRun = 0;
    let currentRun = 0;
    let currentValue = null;
    for (const value of sample.values) {
      if (typeof value !== 'number') {
        currentRun = 0;
        currentValue = null;
        continue;
      }
      if (value === currentValue) currentRun += 1;
      else {
        currentValue = value;
        currentRun = 1;
      }
      longestRun = Math.max(longestRun, currentRun);
    }
    if (longestRun / length >= 0.75) constantPeriodFound = true;
  }
  if (collectedPeriods === 1) onePeriodPondFound = true;
}

check('样本长度均在 36 至 96 条之间', minLength >= 36 && maxLength <= 96, `${minLength}–${maxLength}`);
check('存在仅一个时段有样本的池', onePeriodPondFound);
check('存在整时段缺测样本', nullPeriodFound);
check('存在部分缺测段', partialGapFound);
check('存在连续同值达到 75% 的样本', constantPeriodFound);
check('存在阶段符号缺失条目', missingStageFound);
check('每个池区至少有一个池', data.zones.every((zone) => zone.pondIds.length > 0));

if (failures.length) {
  console.error(failures.join('\n'));
  process.exitCode = 1;
} else {
  console.log(`PASS ${checks.length} data checks · ${data.ponds.length} ponds · ${data.zones.length} zones · ${data.periods.length} periods`);
}
