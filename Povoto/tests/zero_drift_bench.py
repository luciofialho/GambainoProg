"""Bench for the zero and slope from the zero drift test (docs/zero-drift.md, src/ZeroDrift.cpp).

Mirrors the firmware: least squares of the current (mA) against the ambient temperature over the
samples after the warm-up, the slope taken to mbar/C, the mean current and temperature as the new
point A, point B moved by the difference to the old point A taken to the mean temperature with the
new slope, and the conversion with the drift compensation (convertCurrentToPressureAt).

The check: after saving, the pressure read from the test's own samples, compensated at their ambient
temperature, has a mean of ~0 and no trend against the temperature.

Run: python tests/zero_drift_bench.py [ZeroDrift.csv [p0_celsius [p1_celsius]]]
(p0_celsius and p1_celsius of the line at the time of the test; empty or "nan" when it had none.)
"""
import csv
import math
import random
import sys

WARMUP_S = 1800          # DRIFT_WARMUP_SECONDS
MAX_RESIDUAL_MBAR = 2.0  # DRIFT_ZERO_MAX_RESIDUAL_MBAR
MIN_FIT_SAMPLES = 10
MIN_SPAN = 0.5


class Line:
    def __init__(self, p0, t0, p1, t1, bar, slope):
        self.p0, self.t0, self.p1, self.t1, self.bar, self.slope = p0, t0, p1, t1, bar, slope

    def configured(self):
        return self.slope != 0.0 and math.isfinite(self.t0) and math.isfinite(self.t1)

    def shift(self, frm, to):  # pressureThermalShiftMilliamp
        span = self.p1 - self.p0
        if not self.configured() or not math.isfinite(frm) or not math.isfinite(to) or span <= 0 or self.bar <= 0:
            return 0.0
        return self.slope / 1000.0 * span / self.bar * (to - frm)

    def pressure(self, current, celsius):  # convertCurrentToPressureAt, bar
        zero = self.p0 + self.shift(self.t0, celsius)
        b = self.p1 + self.shift(self.t1, celsius)
        return (current - zero) / (b - zero) * self.bar if abs(b - zero) > 1e-6 else 0.0


def regression(xs, ys):
    n = len(xs)
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    sxy = sum((x - mx) * (y - my) for x, y in zip(xs, ys))
    syy = sum((y - my) ** 2 for y in ys)
    b = sxy / sxx
    return mx, my, sxx, sxy, syy, b


def fit(samples, line):
    """samples: (seconds, ta, current). The firmware's fit() in the current domain."""
    used = [s for s in samples if s[0] > WARMUP_S and math.isfinite(s[1]) and s[2] > 0]
    r = {"samples": len(used), "valid": False}
    if len(used) < MIN_FIT_SAMPLES:
        return r
    ts, cs = [s[1] for s in used], [s[2] for s in used]
    r["tMin"], r["tMax"] = min(ts), max(ts)
    if not r["tMax"] - r["tMin"] >= MIN_SPAN:
        return r
    mt, mi, sxx, sxy, syy, b = regression(ts, cs)
    n = len(used)
    sd = math.sqrt(max(0.0, syy - b * sxy) / (n - 2))
    mbar = 1000.0 * line.bar / (line.p1 - line.p0)  # mbar per mA of the stored line
    r.update(valid=True, meanCurrent=mi, meanCelsius=mt, slopeMilliamp=b, slope=b * mbar,
             slopeError=sd / math.sqrt(sxx) * mbar, r2=sxy * sxy / (sxx * syy), residual=sd * mbar)
    # Residuals against the time: drift that is not thermal (mbar/day).
    res = [(c - (mi + b * (t - mt))) * mbar for t, c in zip(ts, cs)]
    _, _, _, _, _, bt = regression([s[0] / 86400.0 for s in used], res)
    r["residualPerDay"] = bt
    return r


def save_zero_and_slope(line, f):
    """saveZeroDriftZero(): the new line, and the difference (mA) to the old point A at the mean temperature."""
    s = f["slopeMilliamp"]
    old_at_mean = line.p0 + (s * (f["meanCelsius"] - line.t0) if math.isfinite(line.t0) else 0.0)
    diff = f["meanCurrent"] - old_at_mean
    p1 = line.p1 + diff
    # mbar/C converted with the span that is stored, so that the compensation moves the zero by the
    # measured mA/C (pressureThermalShiftMilliamp scales the slope by the stored span).
    slope = s * 1000.0 * line.bar / (p1 - f["meanCurrent"])
    return Line(f["meanCurrent"], f["meanCelsius"], p1, line.t1, line.bar, slope), diff


def check(samples, before, after, label):
    used = [s for s in samples if s[0] > WARMUP_S and math.isfinite(s[1]) and s[2] > 0]
    ts = [s[1] for s in used]
    ps = [1000.0 * after.pressure(s[2], s[1]) for s in used]
    _, mean, _, _, _, trend = regression(ts, ps)
    print(f"  {label}: after saving, read {mean:+.4f} mbar mean, {trend:+.5f} mbar/C against T")
    return mean, trend


def report(f, line):
    if not f["valid"]:
        print("  no fit:", f)
        return
    mbar = 1000.0 * line.bar / (line.p1 - line.p0)
    print(f"  {f['samples']} samples after {WARMUP_S // 60} min, T {f['tMin']:.2f} to {f['tMax']:.2f} C")
    print(f"  slope {f['slope']:.3f} +-{f['slopeError']:.3f} mbar/C ({f['slopeMilliamp']:.5f} mA/C), "
          f"R2 {f['r2']:.4f}, residual sd {f['residual']:.3f} mbar")
    print(f"  mean current {f['meanCurrent']:.4f} mA at {f['meanCelsius']:.3f} C; "
          f"residuals against time {f['residualPerDay']:+.3f} mbar/day")
    s = f["slopeMilliamp"]
    old_at_mean = line.p0 + (s * (f["meanCelsius"] - line.t0) if math.isfinite(line.t0) else 0.0)
    d = f["meanCurrent"] - old_at_mean
    print(f"  difference to the stored zero at {f['meanCelsius']:.2f} C: {d:+.4f} mA = {d * mbar:+.2f} mbar")


def synthetic():
    """Known truth: a zero of 4.0 mA at 20 C drifting -0.05 mA/C, plus noise and a warm-up transient."""
    random.seed(1)
    true_zero, true_slope = 4.0, -0.05
    samples = []
    for k in range(1, 1500):
        sec = 60 * k
        t = 18.0 + 3.0 * math.sin(2 * math.pi * sec / 86400.0)
        warm = 0.02 * math.exp(-sec / 600.0)
        samples.append((sec, t, true_zero + true_slope * (t - 20.0) + warm + random.gauss(0, 0.002)))
    worst = 0.0
    for t0 in (float("nan"), 15.0, 25.0):
        for t1 in (10.0, 22.0):
            line = Line(4.03, t0, 14.0, t1, 1.6, -3.0)
            f = fit(samples, line)
            after, _ = save_zero_and_slope(line, f)
            mean, trend = check(samples, line, after, f"p0 at {t0} C, pB at {t1} C")
            worst = max(worst, abs(mean), abs(trend))
            # The compensated zero is the true one at any temperature.
            for t in (10.0, 20.0, 30.0):
                z = true_zero + true_slope * (t - 20.0)
                worst = max(worst, abs(1000.0 * after.pressure(z, t)) / 10.0)
    f = fit(samples, Line(4.0, float("nan"), 14.0, 20.0, 1.6, 0.0))
    print(f"  slope {f['slopeMilliamp']:.5f} mA/C (true {true_slope}), zero at 20 C "
          f"{f['meanCurrent'] + f['slopeMilliamp'] * (20.0 - f['meanCelsius']):.4f} mA (true {true_zero})")
    ok = worst < 0.05 and abs(f["slopeMilliamp"] - true_slope) < 0.001
    print("  synthetic:", "OK" if ok else "FAILED")
    return ok


def load(path):
    samples, line = [], None
    with open(path, newline="", encoding="utf-8") as fh:
        for row in csv.DictReader(fh, delimiter=";"):
            num = lambda k: float(row[k].replace(",", ".")) if row.get(k, "").strip() else float("nan")
            samples.append((int(row["t_s"]), num("T_amb_C"), num("I_mA")))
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
    print(" with the warm-up discard:")
    f = fit(samples, line)
    report(f, line)
    if not f["valid"]:
        return False
    print("  zero offered" if f["residual"] <= MAX_RESIDUAL_MBAR else "  zero NOT offered: residual sd above limit")
    check_t1 = t1 if math.isfinite(t1) else 20.0  # the compensation needs it; any value checks the math
    line.t1 = check_t1
    after, _ = save_zero_and_slope(line, f)
    print(f"  saved: p0 {after.p0:.4f} mA at {after.t0:.2f} C, pB {after.p1:.4f} mA at {after.t1} C, "
          f"slope {after.slope:.3f} mbar/C")
    mean, trend = check(samples, line, after, "own samples")
    return abs(mean) < 0.05 and abs(trend) < 0.01


if __name__ == "__main__":
    print("synthetic:")
    ok = synthetic()
    if len(sys.argv) > 1:
        arg = lambda i: float(sys.argv[i]) if len(sys.argv) > i and sys.argv[i] else float("nan")
        ok = real(sys.argv[1], arg(2), arg(3)) and ok
    sys.exit(0 if ok else 1)
