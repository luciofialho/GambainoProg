"""Bench test of the diagnostic polytropic exponent (docs/feedback.md, section 2).

Line-by-line mirror of include/PolytropicFit.h (keep both in step) and of the sample collection and
estimate in src/PressureControl.cpp (collectPolytropicPressureSample, estimatePreviousReliefPolytropicExponent).
Synthetic checks: a concave rise with noise, c = 0 against a line, a long interval with a temperature
swing after the window, a missing sample, a late first sample and too few samples.
With a lot file (Relief and Cold sheets, 30 s Cold rows): line on the last 16 samples (old firmware),
parabola on the first 24 (new) and parabola on the whole interval, for the vents in the range given.
Run: python tests/polytropic_fit_bench.py ["160 (11).xlsx" [first_vent last_vent]]
"""
import math
import random
import statistics
import sys

MAX_SAMPLES = 24
MIN_SAMPLES = 12
FIRST_SAMPLE_MAX_MINUTES = 4.0
EXPONENT_MIN = 0.5
EXPONENT_MAX = 2.0
SETTLE_MS = 3 * 60000
SAMPLE_INTERVAL_MS = 30000


def fit_parabola(x, y):
    """(a, b, c, rms) or None; x in minutes, y in bar."""
    n = len(x)
    if n < 3:
        return None
    y0 = y[0]
    s0 = s1 = s2 = s3 = s4 = t0 = t1 = t2 = 0.0
    for xi, yv in zip(x, y):
        xx, yi = xi * xi, yv - y0
        s0 += 1; s1 += xi; s2 += xx; s3 += xx * xi; s4 += xx * xx
        t0 += yi; t1 += xi * yi; t2 += xx * yi
    det = s0 * (s2 * s4 - s3 * s3) - s1 * (s1 * s4 - s3 * s2) + s2 * (s1 * s3 - s2 * s2)
    if not abs(det) > 1e-12:
        return None
    da = t0 * (s2 * s4 - s3 * s3) - s1 * (t1 * s4 - s3 * t2) + s2 * (t1 * s3 - s2 * t2)
    db = s0 * (t1 * s4 - s3 * t2) - t0 * (s1 * s4 - s3 * s2) + s2 * (s1 * t2 - t1 * s2)
    dc = s0 * (s2 * t2 - t1 * s3) - s1 * (s1 * t2 - t1 * s2) + t0 * (s1 * s3 - s2 * s2)
    a, b, c = da / det, db / det, dc / det
    if not all(math.isfinite(v) for v in (a, b, c)):
        return None
    ssr = sum(((yv - y0) - (a + b * xi + c * xi * xi)) ** 2 for xi, yv in zip(x, y))
    return a + y0, b, c, math.sqrt(ssr / n)


def exponent(p_before_abs, p_after_abs, p_settled_abs):
    if not (p_after_abs > 0 and p_settled_abs > p_after_abs and p_before_abs > p_settled_abs):
        return float("nan")
    n = math.log(p_after_abs / p_before_abs) / math.log(p_settled_abs / p_before_abs)
    return n if math.isfinite(n) and EXPONENT_MIN <= n <= EXPONENT_MAX else float("nan")


def collect(readings, close_ms):
    """Firmware collection: from 3 min after closing, >= 30 s apart, the first MAX_SAMPLES."""
    out, last = [], None
    for t, p in readings:
        if len(out) >= MAX_SAMPLES or t - close_ms < SETTLE_MS:
            continue
        if last is not None and t - last < SAMPLE_INTERVAL_MS:
            continue
        out.append((t, p))
        last = t
    return out


def estimate(samples, close_ms, after_ms, p_before, p_after, patm):
    """(exponent, fit) as estimatePreviousReliefPolytropicExponent; (nan, None) without a fit."""
    if len(samples) < MIN_SAMPLES or after_ms < close_ms:
        return float("nan"), None
    x, y, previous = [], [], None
    for i, (t, p) in enumerate(samples):
        elapsed = t - close_ms
        if (not math.isfinite(p) or elapsed < SETTLE_MS or t < after_ms or
                (i == 0 and elapsed > FIRST_SAMPLE_MAX_MINUTES * 60000) or
                (i and (elapsed <= previous or elapsed - previous < SAMPLE_INTERVAL_MS))):
            return float("nan"), None
        previous = elapsed
        x.append((t - after_ms) / 60000.0)
        y.append(p)
    fit = fit_parabola(x, y)
    if fit is None:
        return float("nan"), None
    return exponent(p_before + patm, p_after + patm, fit[0] + patm), fit


def fit_line(x, y):
    n = len(x)
    sx, sy = sum(x), sum(y)
    sxx, sxy = sum(v * v for v in x), sum(u * v for u, v in zip(x, y))
    d = n * sxx - sx * sx
    if d <= 0:
        return None
    b = (n * sxy - sx * sy) / d
    return (sy - b * sx) / n, b


# --- synthetic -------------------------------------------------------------------------------------
PATM = 0.93
P_BEFORE = 1.96
N_TRUE = 1.23
CLOSE_MS = 0
AFTER_MS = 8000          # post-relief reading, 8 s after closing


def rise(p_s, b, c, minutes, noise, extra=lambda m: 0.0, seed=1):
    random.seed(seed)
    out = []
    t = 0
    while t <= minutes * 60000:
        m = (t - AFTER_MS) / 60000.0
        p = p_s + b * m + c * m * m + extra(m) + random.uniform(-noise, noise)
        out.append((t, p))
        t += 1000
    return out


def p_after_for(p_s):
    return (P_BEFORE + PATM) * ((p_s + PATM) / (P_BEFORE + PATM)) ** N_TRUE - PATM


def check(name, good, detail):
    print("  %-52s %s  %s" % (name, "ok  " if good else "FAIL", detail))
    return good


def synthetic():
    ok = True
    p_s = 1.850
    p_after = p_after_for(p_s)
    worst_a = worst_n = 0.0
    for seed in range(20):
        r = rise(p_s, 0.007, -0.00006, 17, 0.0002, seed=seed)
        n, fit = estimate(collect(r, CLOSE_MS), CLOSE_MS, AFTER_MS, P_BEFORE, p_after, PATM)
        worst_a = max(worst_a, abs(fit[0] - p_s) if fit else 1)
        worst_n = max(worst_n, abs(n - N_TRUE) if math.isfinite(n) else 1)
    ok &= check("concave rise, 17 min, noise +-0.2 mbar (20 seeds)", worst_a < 0.0004 and worst_n < 0.01,
                "worst |a-Ps| %.2f mbar, worst |n-%.2f| %.4f" % (1000 * worst_a, N_TRUE, worst_n))

    r = rise(p_s, 0.007, 0.0, 17, 0.0002, seed=5)
    s = collect(r, CLOSE_MS)
    n, fit = estimate(s, CLOSE_MS, AFTER_MS, P_BEFORE, p_after, PATM)
    line = fit_line([(t - AFTER_MS) / 60000.0 for t, _ in s], [p for _, p in s])
    ok &= check("c = 0: parabola reproduces the line", fit is not None and abs(fit[0] - line[0]) < 0.0004
                and abs(fit[2]) < 0.00003, "a - a_line %.2f mbar, c %.4f mbar/min2" % (
                    1000 * (fit[0] - line[0]), 1000 * fit[2]))

    # Chilling cycles from 15 min: 0.6 C (~6 mbar at 1.9 bar) down in 5 min, back in 20 min.
    def swing(m):
        if m <= 15:
            return 0.0
        phase = (m - 15) % 25
        return -0.006 * (phase / 5 if phase < 5 else 1 - (phase - 5) / 20)
    r = rise(p_s, 0.007, -0.00006, 60, 0.0002, extra=swing, seed=7)
    n, fit = estimate(collect(r, CLOSE_MS), CLOSE_MS, AFTER_MS, P_BEFORE, p_after, PATM)
    full = [(t, p) for t, p in r if t - CLOSE_MS >= SETTLE_MS and t % 30000 == 0]
    whole = fit_parabola([(t - AFTER_MS) / 60000.0 for t, _ in full], [p for _, p in full])
    ok &= check("60 min, 6 mbar chilling cycles after 15 min", abs(fit[0] - p_s) < 0.0005 and
                abs(whole[0] - p_s) > 0.001, "window %.2f mbar, whole interval %.2f mbar" % (
                    1000 * (fit[0] - p_s), 1000 * (whole[0] - p_s)))

    s = collect(r, CLOSE_MS)
    holed = s[:8] + s[11:]
    n, fit = estimate(holed, CLOSE_MS, AFTER_MS, P_BEFORE, p_after, PATM)
    ok &= check("three samples missing in the middle", fit is not None and abs(fit[0] - p_s) < 0.001,
                "a - Ps %.2f mbar, %d samples" % (1000 * (fit[0] - p_s), len(holed)))

    late = collect([(t, p) for t, p in r if t >= 4 * 60000 + 1000], CLOSE_MS)
    n, fit = estimate(late, CLOSE_MS, AFTER_MS, P_BEFORE, p_after, PATM)
    ok &= check("first sample after 4 min: no estimate", fit is None, "first at %.2f min" % (late[0][0] / 60000))

    short = collect([(t, p) for t, p in r if t < 8.5 * 60000], CLOSE_MS)
    n, fit = estimate(short, CLOSE_MS, AFTER_MS, P_BEFORE, p_after, PATM)
    ok &= check("interval < 8.5 min (< 12 samples): no estimate", fit is None and len(short) < MIN_SAMPLES,
                "%d samples" % len(short))
    return ok


# --- lot file --------------------------------------------------------------------------------------
def num(v):
    try:
        return float(str(v).replace(",", "."))
    except (TypeError, ValueError):
        return float("nan")


def read_sheets(path):
    import openpyxl
    wb = openpyxl.load_workbook(path, read_only=True, data_only=True)
    sheets = {}
    for name in ("Relief", "Cold"):
        rows = wb[name].iter_rows(values_only=True)
        header = next(rows)
        ix = {h: i for i, h in enumerate(header) if isinstance(h, str)}
        sheets[name] = (ix, [r for r in rows if r and r[0] is not None])
    return sheets


def lot(path, first, last):
    sheets = read_sheets(path)
    rix, relief = sheets["Relief"]
    cix, cold = sheets["Cold"]
    relief = [r for r in relief if math.isfinite(num(r[rix["ReliefNumber"]]))]
    results = {"old": [], "new": [], "whole": [], "fw": []}
    covered = {"old": 0, "new": 0, "intervals": 0}
    ci = 0
    for cur, nxt in zip(relief, relief[1:]):
        number = int(num(cur[rix["ReliefNumber"]]))
        opened = num(cur[rix["ValveOpenedMillis"]])
        close = opened + 1000 * num(cur[rix["GasOpeningSeconds"]])
        after_ms = num(cur[rix["PressureAfterReliefMillis"]])
        next_open = num(nxt[rix["ValveOpenedMillis"]])
        if not (next_open > after_ms > close > opened):   # reboot in between or missing data
            continue
        while ci < len(cold) and cold[ci][0] < cur[0]:
            ci += 1
        readings, j = [], ci
        while j < len(cold) and cold[j][0] <= nxt[0]:
            t = num(cold[j][cix["Millis"]])
            if close < t < next_open:
                readings.append((t, num(cold[j][cix["Pressure"]])))
            j += 1
        p_before, p_after = num(cur[rix["PressureOnReliefMeasured"]]), num(cur[rix["PressureAfterRelief"]])
        patm = num(cur[rix["AtmosphericPressure"]])
        settled = [(t, p) for t, p in readings if t - close >= SETTLE_MS]
        covered["intervals"] += 1
        old = settled[-16:]
        n_old = float("nan")
        if len(old) >= 8:
            line = fit_line([(t - after_ms) / 60000.0 for t, _ in old], [p for _, p in old])
            n_old = exponent(p_before + patm, p_after + patm, line[0] + patm) if line else n_old
        n_new, _ = estimate(collect(readings, close), close, after_ms, p_before, p_after, patm)
        covered["old"] += math.isfinite(n_old)
        covered["new"] += math.isfinite(n_new)
        if not first <= number <= last:
            continue
        whole = fit_parabola([(t - after_ms) / 60000.0 for t, _ in settled], [p for _, p in settled]) \
            if len(settled) >= MIN_SAMPLES else None
        n_whole = exponent(p_before + patm, p_after + patm, whole[0] + patm) if whole else float("nan")
        n_fw = num(nxt[rix["PolytropicEstimatedExponent"]]) if "PolytropicEstimatedExponent" in rix else float("nan")
        for k, v in (("old", n_old), ("new", n_new), ("whole", n_whole), ("fw", n_fw)):
            if math.isfinite(v):
                results[k].append(v)
    print("vents %d-%d (exponent of each vent, estimated when the next one opens):" % (first, last))
    for k, label in (("fw", "firmware log (old)"), ("old", "line, last 16 samples (old firmware)"),
                     ("new", "parabola, first 24 samples (new)"), ("whole", "parabola, whole interval")):
        v = results[k]
        print("  %-40s n %3d  median %s  sd %s" % (label, len(v), "%.3f" % statistics.median(v) if v else "-",
                                                  "%.3f" % statistics.stdev(v) if len(v) > 1 else "-"))
    i = covered["intervals"]
    print("whole lot: %d intervals; with an estimate: old %d (%.0f%%), new %d (%.0f%%)" % (
        i, covered["old"], 100.0 * covered["old"] / i, covered["new"], 100.0 * covered["new"] / i))


if __name__ == "__main__":
    print("synthetic:")
    ok = synthetic()
    if len(sys.argv) > 1:
        lo, hi = (int(sys.argv[2]), int(sys.argv[3])) if len(sys.argv) > 3 else (1055, 1107)
        lot(sys.argv[1], lo, hi)
    print("RESULT:", "PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)
