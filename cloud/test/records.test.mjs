// Compatibility of the ingest with every firmware generation still in use
// (Povoto/docs/cloud-plan.md, "Ambientes e versões"). Each file in fixtures/
// holds lines exactly as one generation sends them; a new generation adds a
// file, and no file is removed while a Povoto may still run that firmware.
//   npm test
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync, readdirSync } from 'node:fs';
import { join } from 'node:path';
import { parseBody } from '../src/records.ts';

const NOW = 1790100000; // after every fixture epoch
const dir = join(import.meta.dirname, 'fixtures');
const fixture = name => readFileSync(join(dir, name), 'utf8');

test('every fixture line is accepted', () => {
  for (const name of readdirSync(dir).filter(n => n.endsWith('.ndjson'))) {
    const body = fixture(name);
    const lines = body.split('\n').filter(l => l.trim()).length;
    const parsed = parseBody(body, NOW);
    assert.equal(parsed.rejected, 0, `${name}: rejected lines`);
    const accepted = parsed.records.length + parsed.states.length + parsed.snapshots.length + parsed.acks.length;
    assert.equal(accepted, lines, `${name}: every line counted once`);
  }
});

test('phase 1 record carrying the batch name (before state lines)', () => {
  const { records } = parseBody(fixture('2026-09-phase1-record-with-batch.ndjson'), NOW);
  assert.equal(records[0].batchName, 'Pilsen');
  assert.equal(records[0].og, 1.048);
  assert.equal(records[0].syntheticStart, null);
});

test('phase 1 state line: no phase 2 fields means unknown, not off', () => {
  const { records, states } = parseBody(fixture('2026-10-phase1-record-and-state.ndjson'), NOW);
  assert.equal(records[0].batchName, null);  // absent: keep the stored one
  assert.equal(records[0].rate, null);
  assert.equal(states[0].setpointHash, null);
  assert.equal(states[0].editsAccepted, null);
});

test('phase 2 lines', () => {
  const { records, states, snapshots, acks } = parseBody(fixture('2026-10-phase2.ndjson'), NOW);
  assert.equal(records[0].syntheticStart, 1789990000);
  assert.equal(states[0].setpointHash, '51f4d0c8');
  assert.equal(states[0].editsAccepted, true);
  assert.deepEqual(snapshots.map(s => [s.kind, s.index]), [['sp', 0], ['r', 0]]);
  assert.deepEqual(acks[0], { num: 3, id: 42, ok: true, message: '' });
});

test('dashboard statistics in the state line', () => {
  const { states } = parseBody(fixture('2026-10-dashboard-stats.ndjson'), NOW);
  assert.equal(states[0].tempMode, 'chill');
  assert.equal(states[0].headspaceVolume, 3.2);
  const older = parseBody(fixture('2026-10-phase2.ndjson'), NOW).states[0];
  assert.equal(older.tempMode, null);
  assert.equal(older.headspaceVolume, null);
});

test('statistics pages: added volume, counts and ABV split in the state line', () => {
  const [state] = parseBody(fixture('2026-11-stats-pages.ndjson'), NOW).states;
  assert.equal(state.addedVolume, 2.5);
  assert.equal(state.dumpCount, 2);
  assert.equal(state.additionCount, 3);
  assert.equal(state.abvTotal, 6.1);
  assert.equal(state.abvAdded, 0.8);
  const older = parseBody(fixture('2026-10-dashboard-stats.ndjson'), NOW).states[0];
  assert.equal(older.addedVolume, null);
  assert.equal(older.dumpCount, null);
  assert.equal(older.abvAdded, null);
});

test('a newer firmware: unknown fields are ignored, unknown kinds rejected alone', () => {
  const lines = fixture('2026-10-phase2.ndjson').trim().split('\n');
  const newer = [
    lines[0].replace(/}$/, ',"zz":5}'),          // new field in a record
    lines[1].replace(/}$/, ',"pv":3,"new":"x"}'), // new fields in a state line
    '{"v":1,"k":"future","p":3,"e":1790000600}',  // a kind this cloud does not know
  ].join('\n');
  const parsed = parseBody(newer, NOW);
  assert.equal(parsed.records.length, 1);
  assert.equal(parsed.states.length, 1);
  assert.equal(parsed.rejected, 1);
});

test('no batch open (batch 0): accepted, for the dashboard', () => {
  const { records, states } = parseBody(fixture('2026-10-no-batch.ndjson'), NOW);
  assert.equal(records[0].batch, 0);
  assert.equal(states[0].batch, 0);
  assert.equal(states[0].reliefs, 6);
});

test('manual control (mode 4) and the dashboard texts of Off / manual', async () => {
  const { records } = parseBody(fixture('2026-10-manual-mode.ndjson'), NOW);
  assert.equal(records[0].mode, 4);
  const { dashboardStatus } = await import('../src/format.ts');
  const row = mode => ({ epoch: 1790001800, mode, batch: 0, temp: 18.2, temp_sp: 18, temp_slow: null,
    press: 0.5, press_sp: 0.5, sg: null, abv: null, rate: null, co2_mass: 0, volume: 131.4 });
  const manual = dashboardStatus(row(4), null, 1, NOW);
  assert.deepEqual([manual.batchNumber, manual.batchName, manual.tempTarget, manual.pressureTarget, manual.volume],
    ['N/B', 'Manual control', '18.0', '0.50', '131']);
  const off = dashboardStatus(row(0), null, 1, NOW);
  assert.deepEqual([off.batchNumber, off.batchName, off.tempTarget, off.slowTarget, off.pressureTarget, off.sg],
    ['N/B', 'no batch', '', '', '', '']);
  assert.equal(dashboardStatus(row(2), null, 1, NOW).tempTarget, '18.0');
});

test('time between the last vents ("tblv") and the relief count ("rc"; "nx" of older firmware)', () => {
  const now = parseBody(fixture('2026-10-tblv-reliefs.ndjson'), NOW);
  assert.equal(now.records[0].tblvSeconds, 540);
  assert.equal(now.states[0].reliefs, 57);
  const old = parseBody(fixture('2026-10-phase2.ndjson'), NOW);
  assert.equal(old.records[0].tblvSeconds, null);  // it sent reliefs per hour ("rph"), ignored
  assert.equal(old.states[0].reliefs, 57);
});
