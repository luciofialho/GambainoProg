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

test('SG readings: adjustment and last reading in the state line', () => {
  const [withReading, without] = parseBody(fixture('2026-11-sg-readings.ndjson'), NOW).states;
  assert.equal(withReading.co2Adjust, 1.234);
  assert.deepEqual([withReading.readingEpoch, withReading.readingRegistered, withReading.readingSG,
    withReading.readingSGBefore], [1790000150, 1790000750, 1.01, 1.008]);
  assert.deepEqual([without.co2Adjust, without.readingEpoch, without.readingSG], [0, null, null]);
  const older = parseBody(fixture('2026-11-stats-pages.ndjson'), NOW).states[0];
  assert.deepEqual([older.co2Adjust, older.readingEpoch], [null, null]);
});

test('SG readings: graph correction (Povoto/docs/sg-readings.md, "Gráficos")', async () => {
  const { correctedSgAbv, graphCsv, sgReadingFactor } = await import('../src/format.ts');
  const og = 1.05;
  // Example of the analysis: calculated 1.008, measured 1.010 -> 40/42.
  assert.ok(Math.abs(sgReadingFactor(og, 1.010, 1.008) - 40 / 42) < 1e-12);
  assert.equal(sgReadingFactor(og, 1.049, 1.0495), 1);  // too early
  assert.equal(sgReadingFactor(og, 1.040, 1.010), 1);   // factor out of 0.5-1.5
  assert.equal(sgReadingFactor(null, 1.010, 1.008), 1);
  // Collected at 2000 and 4000, typed half an hour later: the rows before the
  // typing carry the previous adjustment and take the factor.
  const readings = [{ epoch: 2000, registered_epoch: 3800, sg: 1.030, sg_before: 1.028 },
    { epoch: 4000, registered_epoch: 5800, sg: 1.010, sg_before: 1.008 }];
  const row = (epoch, sg, flags = 0) => ({ epoch, sg, abv: 2, flags });
  const f1 = 20 / 22, f2 = 40 / 42;
  const [sg1, abv1] = correctedSgAbv(row(1000, 1.040), og, readings);   // before both
  assert.ok(Math.abs(sg1 - (og - 0.010 * f1 * f2)) < 1e-12);
  assert.ok(Math.abs(abv1 - 2 * f1 * f2) < 1e-12);
  // Continuity at the first reading: the row stored just before the typing
  // (the calculated SG) and the one just after (the measured SG) agree.
  const before = correctedSgAbv(row(3500, 1.028), og, readings)[0];
  const after = correctedSgAbv(row(3800, 1.030), og, readings)[0];
  assert.ok(Math.abs(before - after) < 1e-12);
  assert.deepEqual(correctedSgAbv(row(5800, 1.009), og, readings), [1.009, 2]);   // after the last
  assert.deepEqual(correctedSgAbv(row(1000, 1.040, 4), og, readings), [1.040, 2]); // synthetic
  assert.deepEqual(correctedSgAbv(row(1000, null), og, readings)[0], null);
  const csv = graphCsv([{ ...row(1000, 1.040), temp: 18, temp_sp: 18, press: 1, press_sp: 1, rate: null }],
    og, readings).split('\r\n');
  assert.ok(csv[0].endsWith(';flags;SGStored;ABVStored'));
  assert.ok(csv[1].endsWith(';0;1,04000;2,00'));
});

test('volume rebase: last rebase in the state line (Povoto/docs/volume-rebase.md)', () => {
  const [first, second] = parseBody(fixture('2026-12-volume-rebase.ndjson'), NOW).states;
  assert.deepEqual([first.rebaseEpoch, first.rebaseAnchorEpoch, first.rebaseAnchorSG, first.rebaseSGBefore,
    first.rebaseSGAfter], [1790001400, 0, 1.046, 1.0218, 1.0201]);
  assert.equal(second.rebaseAnchorEpoch, 1790000150);
  const older = parseBody(fixture('2026-11-sg-readings.ndjson'), NOW).states[0];
  assert.deepEqual([older.rebaseEpoch, older.rebaseAnchorEpoch, older.rebaseSGAfter], [null, null, null]);
});

test('volume rebase: graph correction from the anchor, no step', async () => {
  const { correctedSgAbv } = await import('../src/format.ts');
  const og = 1.046;
  const row = (epoch, sg) => ({ epoch, sg, abv: 3, flags: 0 });
  // No reading: the drop from the OG scales by (OG - after) / (OG - before).
  const rebases = [{ epoch: 5000, anchor_epoch: 0, anchor_sg: 1.046, sg_before: 1.0218, sg_after: 1.0201 }];
  const f = (og - 1.0201) / (og - 1.0218);
  const [sg, abv] = correctedSgAbv(row(4000, 1.0300), og, [], rebases);
  assert.ok(Math.abs(sg - (og - 0.016 * f)) < 1e-12);
  assert.ok(Math.abs(abv - 3 * f) < 1e-9);
  // The last stored row before the rebase meets the SG right after it.
  assert.ok(Math.abs(correctedSgAbv(row(4999, 1.0218), og, [], rebases)[0] - 1.0201) < 1e-12);
  assert.deepEqual(correctedSgAbv(row(5000, 1.0200), og, [], rebases), [1.02, 3]); // after it
  // With a reading: only the rows from its collection on, the drop from the measured SG.
  const readings = [{ epoch: 2000, registered_epoch: 2600, sg: 1.030, sg_before: 1.030 }];
  const anchored = [{ epoch: 5000, anchor_epoch: 2000, anchor_sg: 1.030, sg_before: 1.0218, sg_after: 1.0201 }];
  assert.deepEqual(correctedSgAbv(row(1500, 1.0350), og, readings, anchored), [1.035, 3]); // pinned
  const g = (1.030 - 1.0201) / (1.030 - 1.0218);
  assert.ok(Math.abs(correctedSgAbv(row(4000, 1.0250), og, readings, anchored)[0] - (1.030 - 0.005 * g)) < 1e-12);
  // Continuity at the anchor: a row at the collection keeps the measured SG.
  assert.ok(Math.abs(correctedSgAbv(row(2000, 1.0300), og, readings, anchored)[0] - 1.030) < 1e-12);
});
