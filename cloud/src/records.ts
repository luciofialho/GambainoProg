// Cloud log lines as sent by the Povoto (Povoto/docs/cloud-log.md), one JSON
// object per line, forwarded unchanged by the SideKick: history records, and
// batch state lines ("k":"s") of which only the latest is kept.

export interface LogRecord {
  num: number;        // PovotoNum
  epoch: number;      // local epoch, start of the slot
  mode: number;
  batch: number;
  // Only in records of firmware older than the batch state: null = absent.
  batchName: string | null;
  batchDate: string | null;
  og: number | null;
  temp: number | null;
  tempSp: number | null;
  tempSlow: number | null;
  press: number | null;
  pressSp: number | null;
  pressSlow: number | null;
  sg: number | null;
  abv: number | null;
  rate: number | null;
  flags: number;
  volume: number | null;
  co2Mass: number | null;
  tblvSeconds: number | null;  // time between the last vents (s)
  syntheticStart: number | null;
}

// Latest state of one batch: name/date/OG and counters, no history.
export interface StateRecord {
  num: number;
  epoch: number;      // local epoch, start of the slot: orders the versions
  batch: number;
  batchName: string;
  batchDate: string;
  og: number | null;
  chillSeconds: number | null;
  heatSeconds: number | null;
  molHeadspace: number | null;
  molDissolved: number | null;
  molEjected: number | null;
  reliefs: number | null;
  dumpedVolume: number | null;
  // Dashboard statistics; null: older firmware.
  tempMode: 'chill' | 'heat' | 'idle' | null;
  headspaceVolume: number | null;
  addedVolume: number | null;
  dumpCount: number | null;
  additionCount: number | null;
  abvTotal: number | null;
  abvAdded: number | null;
  // SG readings: adjustment (mol) and the last reading (collection and typing
  // times, measured and calculated SG at the collection); null: none, or older
  // firmware.
  co2Adjust: number | null;
  readingEpoch: number | null;
  readingRegistered: number | null;
  readingSG: number | null;
  readingSGBefore: number | null;
  // Volume rebase (Povoto/docs/volume-rebase.md): the last one, in turn with
  // the SG reading; null: none in this state, or older firmware.
  rebaseEpoch: number | null;
  rebaseAnchorEpoch: number | null; // 0 = no SG reading before it (anchor: the OG)
  rebaseAnchorSG: number | null;
  rebaseSGBefore: number | null;
  rebaseSGAfter: number | null;
  // Phase 2: versions of the set point and rule snapshots, edits accepted.
  // null: firmware without phase 2.
  setpointHash: string | null;
  rulesHash: string | null;
  editsAccepted: boolean | null;
}

// Phase 2 snapshot of the set points ("sp") or of one rule ("r"): the data is
// kept as the Povoto sent it; hash = version on the Povoto.
export interface SnapshotRecord {
  num: number;
  epoch: number;
  kind: 'sp' | 'r';
  hash: string;
  index: number;      // rule 0..7; 0 for the set points
  data: string;       // JSON object
}

// Phase 2 answer to a request.
export interface AckRecord {
  num: number;
  id: number;
  ok: boolean;
  message: string;
}

const MIN_EPOCH = 1577836800; // 2020-01-01

function int(value: unknown, min: number, max: number): number | undefined {
  return typeof value === 'number' && Number.isInteger(value) && value >= min && value <= max
    ? value : undefined;
}

function optionalInt(value: unknown, min: number, max: number): number | null | undefined {
  return value === undefined || value === null ? null : int(value, min, max);
}

// A missing or null value is null; anything else must be a finite number.
function num(value: unknown): number | null | undefined {
  if (value === undefined || value === null) return null;
  return typeof value === 'number' && Number.isFinite(value) ? value : undefined;
}

function text(value: unknown, maxLength: number): string | undefined {
  if (value === undefined || value === null) return '';
  return typeof value === 'string' ? value.slice(0, maxLength) : undefined;
}

// Like text(), but a missing key is null (not sent) instead of ''.
function optionalText(value: unknown, maxLength: number): string | null | undefined {
  return value === undefined ? null : text(value, maxLength);
}

function parseObject(line: string): Record<string, unknown> | null {
  try {
    const parsed: unknown = JSON.parse(line);
    if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) return null;
    return parsed as Record<string, unknown>;
  } catch {
    return null;
  }
}

function recordFrom(raw: Record<string, unknown>, nowUtc: number): LogRecord | null {
  if (raw.v !== 1) return null;
  const record = {
    num: int(raw.p, 1, 99),
    // Local epoch is behind UTC here; a day of margin covers any offset.
    epoch: int(raw.e, MIN_EPOCH, nowUtc + 86400),
    mode: int(raw.m, 0, 4),   // 4: manual control
    // 0: no batch open (firmware that keeps the dashboard fed without one)
    batch: int(raw.b, 0, 65535),
    batchName: optionalText(raw.bn, 64),
    batchDate: optionalText(raw.bd, 16),
    og: num(raw.og),
    temp: num(raw.t),
    tempSp: num(raw.ts),
    tempSlow: num(raw.tsl),
    press: num(raw.pr),
    pressSp: num(raw.ps),
    pressSlow: num(raw.psl),
    sg: num(raw.sg),
    abv: num(raw.abv),
    rate: num(raw.r),
    flags: int(raw.f ?? 0, 0, 0xffffffff),
    volume: num(raw.vol),
    co2Mass: num(raw.co2),
    tblvSeconds: num(raw.tblv),
    syntheticStart: raw.ss === undefined ? null : int(raw.ss, MIN_EPOCH, nowUtc + 86400),
  };
  return Object.values(record).some(value => value === undefined) ? null : record as LogRecord;
}

function stateFrom(raw: Record<string, unknown>, nowUtc: number): StateRecord | null {
  if (raw.v !== 1 || raw.k !== 's') return null;
  const state = {
    num: int(raw.p, 1, 99),
    epoch: int(raw.e, MIN_EPOCH, nowUtc + 86400),
    batch: int(raw.b, 0, 65535),
    batchName: text(raw.bn, 64),
    batchDate: text(raw.bd, 16),
    og: num(raw.og),
    chillSeconds: optionalInt(raw.ct, 0, 0xffffffff),
    heatSeconds: optionalInt(raw.ht, 0, 0xffffffff),
    molHeadspace: num(raw.mh),
    molDissolved: num(raw.md),
    molEjected: num(raw.me),
    // "nx" is the key of firmware before the rename (expansions).
    reliefs: optionalInt(raw.rc ?? raw.nx, 0, 0xffffffff),
    dumpedVolume: num(raw.dv),
    // An unknown mode (newer firmware) is not an error: it is just not shown.
    tempMode: raw.tm === 'chill' || raw.tm === 'heat' || raw.tm === 'idle' ? raw.tm : null,
    headspaceVolume: num(raw.hv),
    addedVolume: num(raw.av),
    dumpCount: optionalInt(raw.dc, 0, 0xffffffff),
    additionCount: optionalInt(raw.ac, 0, 0xffff),
    abvTotal: num(raw.ab),
    abvAdded: num(raw.aa),
    co2Adjust: num(raw.ma),
    readingEpoch: raw.gu === undefined || raw.gu === null ? null : int(raw.gu, MIN_EPOCH, nowUtc + 86400),
    readingRegistered: raw.gr === undefined || raw.gr === null ? null : int(raw.gr, MIN_EPOCH, nowUtc + 86400),
    readingSG: num(raw.gm),
    readingSGBefore: num(raw.gb),
    rebaseEpoch: raw.xu === undefined || raw.xu === null ? null : int(raw.xu, MIN_EPOCH, nowUtc + 86400),
    rebaseAnchorEpoch: optionalInt(raw.xa, 0, nowUtc + 86400),
    rebaseAnchorSG: num(raw.xs),
    rebaseSGBefore: num(raw.xb),
    rebaseSGAfter: num(raw.xf),
    setpointHash: hash(raw.hs),
    rulesHash: hash(raw.hr),
    editsAccepted: raw.ae === undefined ? null : raw.ae === 1,
  };
  return Object.values(state).some(value => value === undefined) ? null : state as StateRecord;
}

// 8 hex digits, or null when absent; anything else is invalid.
function hash(value: unknown): string | null | undefined {
  if (value === undefined) return null;
  return typeof value === 'string' && /^[0-9a-f]{8}$/.test(value) ? value : undefined;
}

function snapshotFrom(raw: Record<string, unknown>, nowUtc: number): SnapshotRecord | null {
  if (raw.v !== 1 || (raw.k !== 'sp' && raw.k !== 'r')) return null;
  const num = int(raw.p, 1, 99);
  const epoch = int(raw.e, MIN_EPOCH, nowUtc + 86400);
  const snapshotHash = hash(raw.h);
  const index = raw.k === 'r' ? int(raw.i, 0, 7) : 0;
  const data = raw.d;
  if (num === undefined || epoch === undefined || !snapshotHash || index === undefined ||
      !data || typeof data !== 'object' || Array.isArray(data)) return null;
  return { num, epoch, kind: raw.k, hash: snapshotHash, index, data: JSON.stringify(data) };
}

function ackFrom(raw: Record<string, unknown>): AckRecord | null {
  if (raw.v !== 1 || raw.k !== 'ack') return null;
  const num = int(raw.p, 1, 99);
  const id = int(raw.id, 1, Number.MAX_SAFE_INTEGER);
  const message = text(raw.m, 120);
  if (num === undefined || id === undefined || message === undefined) return null;
  return { num, id, ok: raw.ok === 1, message };
}

// Returns null when the line is not a valid history record.
export function parseRecord(line: string, nowUtc: number): LogRecord | null {
  const raw = parseObject(line);
  return raw ? recordFrom(raw, nowUtc) : null;
}

// Splits an NDJSON body; blank lines are skipped.
export interface Body {
  records: LogRecord[];
  states: StateRecord[];
  snapshots: SnapshotRecord[];
  acks: AckRecord[];
  rejected: number;
}

export function parseBody(body: string, nowUtc: number): Body {
  const parsed: Body = { records: [], states: [], snapshots: [], acks: [], rejected: 0 };
  for (const line of body.split('\n')) {
    const trimmed = line.trim();
    if (!trimmed) continue;
    const raw = parseObject(trimmed);
    if (!raw) { parsed.rejected++; continue; }
    if (raw.k === undefined) {
      const record = recordFrom(raw, nowUtc);
      if (record) parsed.records.push(record); else parsed.rejected++;
    }
    else if (raw.k === 's') {
      const state = stateFrom(raw, nowUtc);
      if (state) parsed.states.push(state); else parsed.rejected++;
    }
    else if (raw.k === 'sp' || raw.k === 'r') {
      const snapshot = snapshotFrom(raw, nowUtc);
      if (snapshot) parsed.snapshots.push(snapshot); else parsed.rejected++;
    }
    else if (raw.k === 'ack') {
      const ack = ackFrom(raw);
      if (ack) parsed.acks.push(ack); else parsed.rejected++;
    }
    else parsed.rejected++;
  }
  return parsed;
}
