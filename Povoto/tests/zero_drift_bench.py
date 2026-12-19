"""Bench for the zero and slope from the zero drift test (docs/zero-drift.md, src/ZeroDrift.cpp).

Mirrors the firmware: least squares of the current (mA) against the ambient temperature over the
samples after the warm-up, the slope taken to mbar/C, the mean current and temperature as the new
point A, point B moved by the difference to the old point A taken to the mean temperature with the
new slope, and the conversion with the compensations (convertCurrentToPressureAt). Since 2026-12-10
also the type of sensor: the fit with the atmospheric-pressure coefficient fixed at 0 (vented) and at
1 mbar/hPa (sealed reference), the verdict, and the Patm compensation of the line.

The check: after saving, the pressure read from the test's own samples, compensated at their ambient
temperature (and Patm), has a mean of ~0 and no trend against the temperature.

Run: python tests/zero_drift_bench.py [ZeroDrift.csv [p0_celsius [p1_celsius]]]
(p0_celsius and p1_celsius of the line at the time of the test; empty or "nan" when it had none.)
"""
import csv
import math
import random
import sys

WARMUP_S = 1800          # DRIFT_WARMUP_SECONDS
MAX_RESIDUAL_MBAR = 4.0  # DRIFT_ZERO_MAX_RESIDUAL_MBAR
MIN_FIT_SAMPLES = 10
MIN_SPAN = 0.5
PATM_MIN_RANGE = 2.0     # DRIFT_PATM_MIN_RANGE_HPA
PATM_MAX_CORR = 0.7      # DRIFT_PATM_MAX_CORRELATION
PATM_MIN_RATIO = 1.15    # DRIFT_PATM_MIN_RATIO
NAN = float("nan")


def valid_patm(p):
    return math.isfinite(p) and 700.0 <= p <= 1100.0


class Line:
    def __init__(self, p0, t0, p1, t1, bar, slope, sealed=False, pa0=NAN, pa1=NAN):
        self.p0, self.t0, self.p1, self.t1, self.bar, self.slope = p0, t0, p1, t1, bar, slope
        self.sealed, self.pa0, self.pa1 = sealed, pa0, pa1

    def configured(self):
        return self.slope != 0.0 and math.isfinite(self.t0) and math.isfinite(self.t1)

    def patm_configured(self):  # pressurePatmCompensationConfigured
        return self.sealed and valid_patm(self.pa0)

    def shift(self, frm, to):  # pressureThermalShiftMilliamp; slope in uA/C (since 2026-12-09)
        if not self.configured() or not math.isfinite(frm) or not math.isfinite(to):
            return 0.0
        return self.slope / 1000.0 * (to - frm)

    def pb_patm(self):
        return self.pa1 if valid_patm(self.pa1) else self.pa0

    def gain(self):  # pressureLineMbarPerMilliamp
        span = self.p1 + self.shift(self.t1, self.t0) - self.p0
        mbar = 1000.0 * self.bar + (self.pb_patm() - self.pa0 if self.patm_configured() else 0.0)
        return mbar / span if span > 0 and self.bar > 0 and mbar > 0 else NAN

    def patm_shift(self, frm, to):  # pressurePatmShiftMilliamp
        if not self.patm_configured() or not math.isfinite(to):
            return 0.0
        frm = frm if valid_patm(frm) else self.pa0
        g = self.gain()
        return (to - frm) / g if math.isfinite(g) else 0.0

    def pressure(self, current, celsius, patm=NAN):  # convertCurrentToPressureAt, bar
        zero = self.p0 + self.shift(self.t0, celsius) + self.patm_shift(self.pa0, patm)
        b = self.p1 + self.shift(self.t1, celsius) + self.patm_shift(self.pb_patm(), patm)
        return (current - zero) / (b - zero) * self.bar if abs(b - zero) > 1e-6 else 0.0


def regression(xs, ys):
    n = len(xs)
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    sxy = sum((x - mx) * (y - my) for x, y in zip(xs, ys))
    syy = sum((y - my) ** 2 for y in ys)
    b = sxy / sxx
    return mx, my, sxx, sxy, syy, b


def in_fit(s, need_patm):
    return s[0] > WARMUP_S and math.isfinite(s[1]) and s[2] > 0 and (not need_patm or math.isfinite(s[3]))


def fit(samples, line, sealed=False, need_patm=False):
    """samples: (seconds, ta, current, patm). The firmware's fit() in the current domain."""
    need_patm = need_patm or sealed
    used = [s for s in samples if in_fit(s, need_patm)]
    r = {"samples": len(used), "valid": False, "sealed": sealed}
    pas = [s[3] for s in used if math.isfinite(s[3])]
    mp = sum(pas) / len(pas) if pas else NAN
    r["meanPatm"] = mp
    if len(used) < MIN_FIT_SAMPLES:
        return r
    mbar = line.gain()  # mbar per mA of the stored line
    ts = [s[1] for s in used]
    cs = [s[2] - (s[3] - mp) / mbar if sealed else s[2] for s in used]
    r["tMin"], r["tMax"] = min(ts), max(ts)
    if not r["tMax"] - r["tMin"] >= MIN_SPAN:
        return r
    mt, mi, sxx, sxy, syy, b = regression(ts, cs)
    n = len(used)
    sd = math.sqrt(max(0.0, syy - b * sxy) / (n - 2))
    r.update(valid=True, meanCurrent=mi, meanCelsius=mt, slopeMilliamp=b, slopeMicroamp=b * 1000.0, slope=b * mbar,
             slopeErrorMicroamp=sd / math.sqrt(sxx) * 1000.0, slopeError=sd / math.sqrt(sxx) * mbar,
             r2=sxy * sxy / (sxx * syy), residual=sd * mbar)
    # Residuals against the time: drift that is not thermal (mbar/day).
    res = [(c - (mi + b * (t - mt))) * mbar for t, c in zip(ts, cs)]
    _, _, _, _, _, bt = regression([s[0] / 86400.0 for s in used], res)
    r["residualPerDay"] = bt
    return r


def verdict(samples, line):
    """getZeroDriftResult(): vented against sealed over the samples with a Patm; the fit to save."""
    v, s = fit(samples, line, False, True), fit(samples, line, True, True)
    used = [x for x in samples if in_fit(x, True)]
    why, kind = None, "undecided"
    if not v["valid"] or not s["valid"]:
        why = "no fit with the atmospheric pressure"
    else:
        pas, tas = [x[3] for x in used], [x[1] for x in used]
        _, _, sxx, sxp, _, _ = regression(tas, pas)
        spp = sum((p - sum(pas) / len(pas)) ** 2 for p in pas)
        corr = sxp / math.sqrt(sxx * spp) if sxx > 0 and spp > 0 else NAN
        if not max(pas) - min(pas) >= PATM_MIN_RANGE:
            why = "atmospheric pressure range below 2 hPa"
        elif not abs(corr) <= PATM_MAX_CORR:
            why = f"the atmospheric pressure follows the temperature (r {corr:.2f})"
        elif v["residual"] >= PATM_MIN_RATIO * s["residual"]:
            kind = "sealed"
        elif s["residual"] >= PATM_MIN_RATIO * v["residual"]:
            kind = "vented"
        else:
            why = "the residuals of the two hypotheses are within 15%"
    sealed = kind == "sealed" or (kind == "undecided" and line.sealed)
    chosen = s if sealed else fit(samples, line, False, False)
    return kind, why, v, s, chosen


def save_zero_and_slope(line, f):
    """saveZeroDriftZeroAndSlope(): the new line, and the difference (mA) to the old point A at the mean T (and Patm)."""
    s = f["slopeMilliamp"]
    mbar = line.gain()
    old_at_mean = line.p0 + (s * (f["meanCelsius"] - line.t0) if math.isfinite(line.t0) else 0.0) + \
        ((f["meanPatm"] - line.pa0) / mbar if f["sealed"] and valid_patm(line.pa0) and math.isfinite(f["meanPatm"]) else 0.0)
    diff = f["meanCurrent"] - old_at_mean
    p1 = line.p1 + diff
    # uA/C as measured: the compensation moves the currents by it, whatever the gain.
    return Line(f["meanCurrent"], f["meanCelsius"], p1, line.t1, line.bar, f["slopeMicroamp"], f["sealed"],
                f["meanPatm"] if valid_patm(f["meanPatm"]) else NAN, line.pa1), diff


def check(samples, before, after, label):
    used = [s for s in samples if in_fit(s, after.sealed)]
    ts = [s[1] for s in used]
    ps = [1000.0 * after.pressure(s[2], s[1], s[3]) for s in used]
    _, mean, _, _, _, trend = regression(ts, ps)
    sd = math.sqrt(sum((p - mean) ** 2 for p in ps) / len(ps))
    print(f"  {label}: after saving, read {mean:+.4f} mbar mean (sd {sd:.3f}), {trend:+.5f} mbar/C against T")
    return mean, trend


def report(f, line):
    if not f["valid"]:
        print("  no fit:", f)
        return
    mbar = line.gain()
    print(f"  {f['samples']} samples after {WARMUP_S // 60} min, T {f['tMin']:.2f} to {f['tMax']:.2f} C"
          f"{', sealed' if f['sealed'] else ''}")
    print(f"  slope {f['slopeMicroamp']:.2f} +-{f['slopeErrorMicroamp']:.2f} uA/C ({f['slope']:.3f} +-{f['slopeError']:.3f} "
          f"mbar/C), R2 {f['r2']:.4f}, residual sd {f['residual']:.3f} mbar")
    print(f"  mean current {f['meanCurrent']:.4f} mA at {f['meanCelsius']:.3f} C, {f['meanPatm']:.2f} hPa; "
          f"residuals against time {f['residualPerDay']:+.3f} mbar/day")
    s = f["slopeMilliamp"]
    old_at_mean = line.p0 + (s * (f["meanCelsius"] - line.t0) if math.isfinite(line.t0) else 0.0)
    d = f["meanCurrent"] - old_at_mean
    print(f"  difference to the stored zero at {f['meanCelsius']:.2f} C: {d:+.4f} mA = {d * mbar:+.2f} mbar")


def synthetic():
    """Known truth: a zero of 4.0 mA at 20 C drifting -0.05 mA/C, plus noise and a warm-up transient; the
    atmospheric pressure swings 3 hPa on a 12.4-h period, seen 1:1 (sealed) or not at all (vented)."""
    random.seed(1)
    true_zero, true_slope = 4.0, -0.05
    gain = 1600.0 / 10.0  # mbar/mA of the lines below (1.6 bar over 10 mA)
    worst = 0.0
    ok = True
    for sealed_truth in (False, True):
        samples = []
        for k in range(1, 1500):
            sec = 60 * k
            t = 18.0 + 3.0 * math.sin(2 * math.pi * sec / 86400.0)
            pa = 934.0 + 1.5 * math.sin(2 * math.pi * sec / 44640.0)
            warm = 0.02 * math.exp(-sec / 600.0)
            current = true_zero + true_slope * (t - 20.0) + warm + random.gauss(0, 0.002)
            if sealed_truth:
                current += (pa - 934.0) / gain  # 1 mbar/hPa
            samples.append((sec, t, current, pa))
        line = Line(4.03, NAN, 14.03, 22.0, 1.6, -3.0, False, 934.0, NAN)
        kind, why, v, s, chosen = verdict(samples, line)
        print(f"  truth {'sealed' if sealed_truth else 'vented'}: verdict {kind}{' (' + why + ')' if why else ''}; "
              f"sd vented {v['residual']:.3f} / sealed {s['residual']:.3f} mbar")
        ok = ok and kind == ("sealed" if sealed_truth else "vented")
        for t0 in (NAN, 15.0, 25.0):
            for t1 in (10.0, 22.0):
                line = Line(4.03, t0, 14.03, t1, 1.6, -3.0, False, 933.0, NAN)
                kind, _, _, _, f = verdict(samples, line)
                after, _ = save_zero_and_slope(line, f)
                mean, trend = check(samples, line, after, f"p0 at {t0} C, pB at {t1} C")
                worst = max(worst, abs(mean), abs(trend))
                # The compensated zero is the true one at any temperature (and Patm). The synthetic point B does not
                # follow the true slope, so the saved line's gain is off by up to ~8%: the Patm part of the truth is
                # taken at that gain (1 mbar/hPa on the line's own scale).
                for t in (10.0, 20.0, 30.0):
                    for pa in (925.0, 934.0, 945.0):
                        z = true_zero + true_slope * (t - 20.0) + ((pa - 934.0) / after.gain() if sealed_truth else 0.0)
                        worst = max(worst, abs(1000.0 * after.pressure(z, t, pa)) / 10.0)
        f = fit(samples, Line(4.0, NAN, 14.0, 20.0, 1.6, 0.0), sealed_truth)
        print(f"  slope {f['slopeMilliamp']:.5f} mA/C (true {true_slope}), zero at 20 C "
              f"{f['meanCurrent'] + f['slopeMilliamp'] * (20.0 - f['meanCelsius']):.4f} mA (true {true_zero})")
        ok = ok and abs(f["slopeMilliamp"] - true_slope) < 0.001
    # Sealed line: the gain with points A and B at different Patm.
    line = Line(4.0, 20.0, 14.0, 20.0, 1.6, -50.0, True, 930.0, 940.0)
    g = line.gain()
    print(f"  gain with Patm_B - Patm_A = 10 hPa: {g:.3f} mbar/mA (1610/10 = 161.0)")
    ok = ok and abs(g - 161.0) < 1e-6 and abs(line.pressure(14.0, 20.0, 940.0) - 1.6) < 1e-6
    ok = ok and abs(line.pressure(4.0 + 5.0 / g, 20.0, 935.0)) < 1e-6
    ok = ok and worst < 0.05
    print("  synthetic:", "OK" if ok else "FAILED")
    return ok


def load(path):
    samples, line = [], None
    with open(path, newline="", encoding="utf-8") as fh:
        for row in csv.DictReader(fh, delimiter=";"):
            num = lambda k: float(row[k].replace(",", ".")) if row.get(k, "").strip() else NAN
            samples.append((int(row["t_s"]), num("T_amb_C"), num("I_mA"), num("Patm_hPa")))
            if line is None:
                line = (num("p0_mA"), num("pB_mA"), num("pB_bar"))
    return samples, line


def real(path, t0, t1):
    samples, (p0, p1, bar) = load(path)
    line = Line(p0, t0, p1, t1, bar, 0.0)
    print(f"{path}\n  line p0 {p0:.4f} mA ({t0} C), pB {p1:.4f} mA at {bar:.3f} bar ({t1} C), "
          f"{len(samples)} rows, {samples[-1][0] / 3600:.1f} h")
    global WARMUP_S
    keep = WARMUP_S
    WARMUP_S = 0
    print(" without the warm-up discard:")
    report(fit(samples, line), line)
    WARMUP_S = keep
    kind, why, v, s, f = verdict(samples, line)
    if v["valid"] and s["valid"]:
        print(f" vented: {v['slopeMicroamp']:.2f} uA/C sd {v['residual']:.3f} mbar; sealed: {s['slopeMicroamp']:.2f} uA/C "
              f"sd {s['residual']:.3f} mbar; verdict {kind}{' (' + why + ')' if why else ''}")
    print(" with the warm-up discard (the fit to save):")
    report(f, line)
    if not f["valid"]:
        return False
    print("  zero offered" if f["residual"] <= MAX_RESIDUAL_MBAR else "  zero NOT offered: residual sd above limit")
    check_t1 = t1 if math.isfinite(t1) else 20.0  # the compensation needs it; any value checks the math
    line.t1 = check_t1
    after, _ = save_zero_and_slope(line, f)
    print(f"  saved: p0 {after.p0:.4f} mA at {after.t0:.2f} C, {after.pa0:.2f} hPa, pB {after.p1:.4f} mA at {after.t1} C, "
          f"slope {after.slope:.2f} uA/C, Patm compensation {'on' if after.sealed else 'off'}")
    mean, trend = check(samples, line, after, "own samples")
    return abs(mean) < 0.05 and abs(trend) < 0.01


if __name__ == "__main__":
    print("synthetic:")
    ok = synthetic()
    if len(sys.argv) > 1:
        arg = lambda i: float(sys.argv[i]) if len(sys.argv) > i and sys.argv[i] else NAN
        ok = real(sys.argv[1], arg(2), arg(3)) and ok
    sys.exit(0 if ok else 1)
