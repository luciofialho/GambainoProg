// Responses in the same formats as the Povoto's own endpoints, so its
// /dashboard and /graphs pages run unchanged (Povoto/src/PovotoPages.cpp).
import type { BatchRow, LogRow, SGReadingRow, VolumeRebaseRow } from './db';

const MODE_OFF = 0;
const MODE_FERMENTING = 2;
const MODE_MANUAL = 4;
// GraphHistoryPoint.flags (Povoto/include/GraphHistory.h).
const FLAG_PRESSURE_DISABLED = 1 << 3;

function fixed(value: number | null, decimals: number, missing: string): string {
  return value === null ? missing : value.toFixed(decimals);
}

// formatBatchDateShort() in Povoto_UI.cpp.
export function batchDateShort(date: string): string {
  let match = /^(\d{1,2})\/(\d{1,2})/.exec(date) ?? /^(\d{1,2})-(\d{1,2})$/.exec(date);
  if (match) return `${match[1].padStart(2, '0')}/${match[2].padStart(2, '0')}`;
  match = /^(\d{4})-(\d{1,2})-(\d{1,2})/.exec(date);
  if (match) return `${match[3].padStart(2, '0')}/${match[2].padStart(2, '0')}`;
  return 'n/a';
}

// Local epoch as the device prints it (formatLocalEpochISO in datalog.cpp).
export function localIso(epoch: number): string {
  return new Date(epoch * 1000).toISOString().slice(0, 19);
}

export function localDateTime(epoch: number): string {
  return localIso(epoch).replace('T', ' ').slice(0, 16);
}

export function ageText(seconds: number): string {
  if (seconds < 90) return 'now';
  if (seconds < 90 * 60) return `${Math.round(seconds / 60)} min ago`;
  if (seconds < 36 * 3600) return `${Math.round(seconds / 3600)} h ago`;
  return `${Math.round(seconds / 86400)} days ago`;
}

// handleDashboardStatus(): texts formatted as the device sends them. The
// page shows `updated` below the screen instead of the WiFi indicator, with
// `site` on the left of the same line; the cloud is read-only.
export function dashboardStatus(log: LogRow, batch: BatchRow | null, num: number, site: string,
                                nowLocal: number) {
  // gCO2/L/d with the graph's rule (null outside Fermenting or in a transition),
  // in the device's format (handleDashboardStatus).
  const co2Label = log.mode !== MODE_FERMENTING ? 'g CO2'
    : log.rate === null ? 'gCO2 [---]' : `gCO2 [${log.rate.toFixed(1)}/L/d]`;
  // Off and Manual control: no batch, as on the device ("N/B"; "no batch" or
  // "Manual control"; no date, OG, SG, ABV, CO2; the volume is the fermenter's,
  // sent by the Povoto). Off also has no targets.
  const off = log.mode === MODE_OFF;
  const noBatch = off || log.mode === MODE_MANUAL;
  return {
    batchNumber: noBatch ? 'N/B' : String(log.batch).padStart(4, '0'),
    batchDate: noBatch ? '' : batchDateShort(batch?.date ?? ''),
    povotoNum: String(num),
    batchName: off ? 'no batch' : noBatch ? 'Manual control' : batch?.name ?? '',
    ogLabel: noBatch ? '' : `SG   [ OG=${fixed(batch?.og ?? null, 3, 'n/a')} ]`,
    temperature: fixed(log.temp, 1, 'ERR'),
    tempTarget: off ? '' : fixed(log.temp_sp, 1, 'n/a'),
    slowTarget: off ? '' : fixed(log.temp_slow, 1, 'n/a'),
    pressure: (log.flags & FLAG_PRESSURE_DISABLED) ? 'N/A' : fixed(log.press, 2, 'ERR'),
    pressureTarget: off ? '' : log.press_sp ? log.press_sp.toFixed(2) : 'n/a',
    co2Label: noBatch ? '' : co2Label,
    co2Mass: noBatch ? '' : fixed(log.co2_mass, 0, ''),
    volume: fixed(log.volume, 0, ''),
    sg: noBatch ? '' : fixed(log.sg, 3, ''),
    abv: noBatch ? '' : fixed(log.abv, 2, ''),
    wifiText: '',
    updated: `Updated ${ageText(Math.max(0, nowLocal - log.epoch))}`,
    site,
    wifiBars: 0,
    calibration: ['', '', ''],
    readOnly: true,
    back: { href: '/povotos', label: 'Back' },
    setpointLink: true,   // the set point touch zones open /p/<id>/setpoint
    stats: batchStats(batch),
  };
}

// Statistics view of the dashboard, from the batch state line (every 5 min).
// Temperature mode, headspace and added volume, the counts of dumps and
// additions and the ABV split only from firmware that sends them (otherwise
// "" and the page shows "-").
const TEMP_MODES: Record<string, string> = { chill: 'Chill', heat: 'Heat', idle: 'Idle' };
function batchStats(batch: BatchRow | null) {
  if (!batch || batch.state_epoch === null) return undefined;
  const duration = (seconds: number | null) => {
    if (seconds === null) return '';
    const s = Math.max(0, Math.trunc(seconds));
    const two = (n: number) => String(n).padStart(2, '0');
    return `${Math.trunc(s / 3600)}:${two(Math.trunc(s / 60) % 60)}:${two(s % 60)}`;
  };
  const co2 = (mols: number | null) => mols === null ? ['', ''] : [mols.toFixed(3), (mols * 44.01).toFixed(1)];
  const count = (value: number | null) => value === null ? '' : String(value);
  const abvFermentation = batch.abv_total === null || batch.abv_added === null
    ? null : batch.abv_total - batch.abv_added;
  return {
    tempMode: TEMP_MODES[batch.temp_mode ?? ''] ?? '',
    chillTime: duration(batch.chill_seconds),
    heatTime: duration(batch.heat_seconds),
    headspaceVolume: fixed(batch.headspace_volume, 2, ''),
    dumpedVolume: fixed(batch.dumped_volume, 2, ''),
    addedVolume: fixed(batch.added_volume, 2, ''),
    dumpCount: count(batch.dump_count),
    additionCount: count(batch.addition_count),
    reliefCount: count(batch.reliefs),
    co2Headspace: co2(batch.mol_headspace),
    co2Solution: co2(batch.mol_dissolved),
    co2Vented: co2(batch.mol_ejected),
    co2Adjust: co2(batch.co2_adjust),
    abvFermentation: fixed(abvFermentation, 2, ''),
    abvAdded: fixed(batch.abv_added, 2, ''),
    abvTotal: fixed(batch.abv_total, 2, ''),
  };
}

function csvNumber(value: number | null, decimals: number): string {
  return value === null ? '' : value.toFixed(decimals).replace('.', ',');
}

// Factor of one SG reading on the drop from the OG; 1 when it cannot be
// computed. sgReadingFactor() in Povoto/src/SGReadings.cpp: same limits.
export function sgReadingFactor(og: number | null, measured: number, before: number): number {
  if (og === null || !Number.isFinite(og)) return 1;
  const drop = og - before;
  if (drop < 0.002) return 1;
  const factor = (og - measured) / drop;
  return factor >= 0.5 && factor <= 1.5 ? factor : 1;
}

// SG and ABV corrected by the readings (graphApplySGCorrection on the
// device): a row from before a reading's SG was typed takes its factor;
// synthetic points stay. Then each volume rebase, in order, rescales the drop
// from its anchor A (the last reading before it, or the OG) of the rows from
// the anchor to the rebase: SG' = A - (A - SG) x factor (Povoto/docs/volume-rebase.md).
export function correctedSgAbv(row: LogRow, og: number | null, readings: SGReadingRow[],
                               rebases: VolumeRebaseRow[] = []): [number | null, number | null] {
  if (og === null || (row.flags & 4)) return [row.sg, row.abv];
  let factor = 1;
  for (const r of readings) {
    if (row.epoch < r.registered_epoch) factor *= sgReadingFactor(og, r.sg, r.sg_before);
  }
  let sg = row.sg === null ? null : og - (og - row.sg) * factor;
  let abv = row.abv === null ? null : row.abv * factor;
  for (const r of rebases) {
    if (sg === null || row.epoch >= r.epoch || row.epoch < r.anchor_epoch) continue;
    const anchor = r.anchor_epoch ? r.anchor_sg : og;
    const f = sgReadingFactor(anchor, r.sg_after, r.sg_before);
    if (f === 1) continue;
    const before = sg;
    sg = anchor - (anchor - before) * f;
    if (abv !== null && og - before > 0.002) abv *= (og - sg) / (og - before);
  }
  return [sg, abv];
}

// handleGraphsCSV(): semicolons, decimal commas, blank for missing values.
// SG and ABV_percent corrected by the SG readings; the stored values close the row.
export function graphCsv(rows: LogRow[], og: number | null = null, readings: SGReadingRow[] = [],
                         rebases: VolumeRebaseRow[] = []): string {
  const lines = ['epoch_local;datetime_local;SG;TempC;TempSetpointC;PressureBar;' +
    'PressureSetpointBar;gCO2_L_d;ABV_percent;flags;SGStored;ABVStored'];
  for (const row of rows) {
    const [sg, abv] = correctedSgAbv(row, og, readings, rebases);
    lines.push([row.epoch, localIso(row.epoch), csvNumber(sg, 5), csvNumber(row.temp, 2),
      csvNumber(row.temp_sp, 2), csvNumber(row.press, 3), csvNumber(row.press_sp, 3),
      csvNumber(row.rate, 3), csvNumber(abv, 2), row.flags, csvNumber(row.sg, 5),
      csvNumber(row.abv, 2)].join(';'));
  }
  return lines.join('\r\n') + '\r\n';
}

function hoursMinutes(seconds: number | null): string {
  if (seconds === null) return '-';
  const minutes = Math.floor(seconds / 60);
  return `${Math.floor(minutes / 60)}h ${String(minutes % 60).padStart(2, '0')}m`;
}

function mol(value: number | null): string {
  return value === null ? '-' : value.toFixed(2);
}

// Latest batch state (counters), or '' when none was received.
export function batchStateText(batch: BatchRow): string {
  if (batch.state_epoch === null) return '';
  return `Chiller ${hoursMinutes(batch.chill_seconds)} · Heater ${hoursMinutes(batch.heat_seconds)}` +
    ` · Reliefs ${batch.reliefs ?? '-'} · CO2 mol: headspace ${mol(batch.mol_headspace)},` +
    ` dissolved ${mol(batch.mol_dissolved)}, ejected ${mol(batch.mol_ejected)}` +
    ` · Dumped ${batch.dumped_volume === null ? '-' : `${batch.dumped_volume.toFixed(1)} L`}` +
    ` (at ${localDateTime(batch.state_epoch)})`;
}

export function batchLabel(batch: BatchRow): string {
  const date = batch.date ? ` (${batch.date})` : '';
  return `${batch.batch} - ${batch.name || 'no name'}${date}`;
}
