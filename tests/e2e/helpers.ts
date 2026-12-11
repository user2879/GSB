import { expect, type Page } from '@playwright/test';
import { readFileSync } from 'node:fs';
import { createState, applyCommand } from '../../src/core/reducer';
import type { BaselineFinal, EditCommand, MapData, Placement } from '../../src/core/types';

export function loadMap(dataset = 'standard'): MapData {
  return JSON.parse(readFileSync(`public/data/${dataset}/map.json`, 'utf8')) as MapData;
}

export function loadFinal(dataset = 'standard'): BaselineFinal {
  return JSON.parse(readFileSync(`public/data/${dataset}/final.json`, 'utf8')) as BaselineFinal;
}

export function expectedFinal(dataset = 'standard'): Map<string, Placement> {
  const data = loadMap(dataset);
  const finalDoc = loadFinal(dataset);
  const state = createState(data.placements);
  for (const command of finalDoc.edits) applyCommand(state, command);
  return new Map(Object.entries(state.placements));
}

export async function waitEditable(page: Page): Promise<void> {
  await page.waitForFunction(() => window.__tactileMap?.editable === true);
}

export async function replayEdits(page: Page, edits: EditCommand[]): Promise<void> {
  await page.evaluate((batch) => {
    for (const command of batch) window.__prebootApi!.dispatch(command);
  }, edits);
}

export async function currentPlacements(page: Page): Promise<Record<string, Placement>> {
  return page.evaluate(() => (window.__tactileMap!.getState() as { placements: Record<string, Placement> }).placements);
}

export async function assertMatchesFinal(page: Page, dataset = 'standard'): Promise<void> {
  const expected = expectedFinal(dataset);
  const actual = await currentPlacements(page);
  expect(Object.keys(actual).sort()).toEqual([...expected.keys()].sort());
  const mismatches: string[] = [];
  for (const [id, wanted] of expected) {
    const got = actual[id];
    if (!got) {
      mismatches.push(`missing ${id}`);
      continue;
    }
    if (got.x !== wanted.x || got.y !== wanted.y || got.layerId !== wanted.layerId || got.seq !== wanted.seq) {
      mismatches.push(`${id}: got ${JSON.stringify(got)} want ${JSON.stringify(wanted)}`);
    }
  }
  expect(mismatches, mismatches.slice(0, 5).join(' | ')).toEqual([]);
}

export async function historyRows(page: Page): Promise<string[]> {
  return page.$$eval('[data-testid^="history-row-"]', (rows) =>
    rows.map((row) => (row as HTMLElement).dataset.gestureId ?? ''),
  );
}

