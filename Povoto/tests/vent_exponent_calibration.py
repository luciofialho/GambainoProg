"""Post-relief exponent measured by the venting test, phi(P, t), and its effect on a batch (analysis only).

The settled pressure after a vent comes from the reading right after closing through a polytropic
exponent n (adjustedPressureForPostRelief, fixed n = ventExponent, 1.29). The venting test measures the
exponent of every release, n = ln(P_close/P1) / ln(P2/P1) (VentModel::releaseExponent, P2 settled), with
the same kind of reading. As a fraction of the adiabatic one, phi = (n - 1) / (gamma - 1) (gamma 1.40 for
the air of the test), it depends on the pressure and on the opening time. This script:

  1. fits phi to the releases of the venting tests (CSV of /calibration/venting.csv):
       linear    phi = a + b P + c t                  (level releases of 1.5-8 s only)
       rational  phi = (a + b P) / (1 + t / tau)      (level releases and the steps of 35-62 s)
     P = mean of P1 and P2 (gauge bar), t = real opening (s); robustness per test, with and without the
     first release, with the level of 0.25 bar, weighted by the reading noise;
  2. replays the Relief sheet of a batch log (.xlsx of the Google log) with
       n = 1 + (gamma_gas - 1) phi(P, t),  gamma_gas = gamma of the air/CO2 mixture (docs/vent.md, section 4)
     in the settled pressure and in the cooling factor of the count, and prints the apparent headspace per
     pressure band and its slope against the pressure, before and after;
  3. compares the board's diagnostic exponent (PolytropicEstimatedExponent, the parabola after 3 min) with
     the predicted n, per band;
  4. prints the reading delays (the batch reads ~0.40 s after closing; the test, the median of the
     samples from 0.40 s to its first sample >= 0.5 s: the coefficients belong to that instant).

Run:  python tests/vent_exponent_calibration.py [--csv A.csv B.csv] [--xlsx "D:/Downloads/001 (3).xlsx"]
Needs numpy and openpyxl. Nothing here changes the firmware.
"""
import argparse
import math
import os
import statistics
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import air_vref_replay as ar  # noqa: E402
import vent_model as vm  # noqa: E402
import venting_fit as vf  # noqa: E402

CALIB = "A:/Nuvem/Povoto/Calibracoes/ComissionamentoAim/"
DEFAULT_CSVS = [CALIB + "PovotoCalibration-Venting-FMT1-202610262229.csv",
                CALIB + "PovotoCalibration-Venting-FMT1-202610270616.csv"]
DEFAULT_XLSX = "D:/Downloads/001 (3).xlsx"
GAMMA_TEST = vm.GAMMA_AIR
PHI_MIN, PHI_MAX = 0.3, 1.2        # clamp proposed for the firmware
READING_SIGMA_BAR = 0.0003         # VT_SETTLE_BAR: error of each reading, for the weighted fit
BANDS = [(0.45, 0.55), (0.55, 0.75), (0.75, 0.95), (0.95, 1.05)]
FIRST_AIR_VENTS = 6                # vents 1-6 of the batch of 29/11 were 60-65% air


# ----- venting test -----

def raw_exponent(p1, pc, p2, patm):
    num = math.log((pc + patm) / (p1 + patm))
    den = math.log((p2 + patm) / (p1 + patm))
    return num / den if den != 0 else float("nan")


def load_releases(paths):
    rows = []
    for fi, path in enumerate(paths):
        for key, test in vf.load(path).items():
            patm = vf.number(test["meta"]["patm_bar"])
            for r in test["releases"]:
                if not (math.isfinite(r["p_close"]) and r["p1"] > r["p2"] + 0.001 and r["t"] > 0.2):
                    continue
                n = raw_exponent(r["p1"], r["p_close"], r["p2"], patm)
                if not math.isfinite(n):
                    continue
                # noise of phi from an error of READING_SIGMA_BAR in each of P1, P_close and P2
                grads = []
                for name in ("p1", "p_close", "p2"):
                    q = dict(p1=r["p1"], p_close=r["p_close"], p2=r["p2"])
                    q[name] += 1e-5
                    grads.append((raw_exponent(q["p1"], q["p_close"], q["p2"], patm) - n) / 1e-5)
                sigma = READING_SIGMA_BAR * math.sqrt(sum(g * g for g in grads)) / (GAMMA_TEST - 1.0)
                rows.append(dict(file=fi, name=os.path.basename(path)[-16:-4], release=r["release"],
                                 level=r["level"], kind=r["kind"], t=r["t"], p1=r["p1"], p2=r["p2"],
                                 pc=r["p_close"], P=0.5 * (r["p1"] + r["p2"]), n=n,
                                 phi=(n - 1.0) / (GAMMA_TEST - 1.0), sigma=sigma))
    return rows


def select(rows, keep_first=True, p1_min=0.35, t_min=1.5, t_max=8.5, steps=False, files=None):
    out = []
    for r in rows:
        if files is not None and r["file"] not in files:
            continue
        if r["kind"] == "step":
            if steps and r["p1"] > p1_min:
                out.append(r)
            continue
        if (keep_first or r["release"] != 1) and t_min <= r["t"] <= t_max and r["p1"] > p1_min:
            out.append(r)
    return out


def weighted_ls(X, y, w):
    sw = np.sqrt(w)
    beta, *_ = np.linalg.lstsq(X * sw[:, None], y * sw, rcond=None)
    e = y - X @ beta
    dof = max(1, len(y) - X.shape[1])
    s2 = float(np.sum(w * e * e) / dof)
    cov = s2 * np.linalg.inv((X * w[:, None]).T @ X)
    return beta, np.sqrt(np.diag(cov)), e


class Linear:
    label = "linear a + bP + ct"

    def fit(self, sel, weighted=False):
        P = np.array([r["P"] for r in sel]); T = np.array([r["t"] for r in sel])
        y = np.array([r["phi"] for r in sel])
        w = np.array([1.0 / r["sigma"] ** 2 for r in sel]) if weighted else np.ones(len(sel))
        X = np.column_stack([np.ones_like(P), P, T])
        self.coef, self.se, e = weighted_ls(X, y, w)
        self.rms = float(np.sqrt(np.mean(e * e)))
        self.n = len(sel)
        self.p_range = (min(r["p2"] for r in sel), max(r["p1"] for r in sel))
        self.t_range = (min(T), max(T))
        return self

    def phi(self, p, t):
        p = min(max(p, self.p_range[0]), self.p_range[1])
        t = min(max(t, self.t_range[0]), self.t_range[1])
        a, b, c = self.coef
        return a + b * p + c * t

    def text(self):
        return ("a %.4f (%.4f)  b %+.4f (%.4f)/bar  c %+.4f (%.4f)/s" %
                (self.coef[0], self.se[0], self.coef[1], self.se[1], self.coef[2], self.se[2]))


class Rational:
    label = "rational (a + bP) / (1 + t/tau)"

    def _ls(self, tau, P, T, y, w):
        X = np.column_stack([1.0 / (1.0 + T / tau), P / (1.0 + T / tau)])
        beta, _, e = weighted_ls(X, y, w)
        return float(np.sum(w * e * e)), beta

    def fit(self, sel, weighted=False):
        P = np.array([r["P"] for r in sel]); T = np.array([r["t"] for r in sel])
        y = np.array([r["phi"] for r in sel])
        w = np.array([1.0 / r["sigma"] ** 2 for r in sel]) if weighted else np.ones(len(sel))
        lo, hi = math.log(1.0), math.log(1000.0)   # golden section on ln(tau)
        g = (math.sqrt(5) - 1) / 2
        for _ in range(80):
            x1, x2 = hi - g * (hi - lo), lo + g * (hi - lo)
            if self._ls(math.exp(x1), P, T, y, w)[0] < self._ls(math.exp(x2), P, T, y, w)[0]:
                hi = x2
            else:
                lo = x1
        tau = math.exp(0.5 * (lo + hi))
        _, (a, b) = self._ls(tau, P, T, y, w)
        self.coef = np.array([a, b, tau])
        # standard errors from the Jacobian of the three parameters
        f = (a + b * P) / (1.0 + T / tau)
        e = y - f
        J = np.column_stack([1.0 / (1.0 + T / tau), P / (1.0 + T / tau), (a + b * P) * T / (tau + T) ** 2])
        dof = max(1, len(y) - 3)
        s2 = float(np.sum(w * e * e) / dof)
        self.se = np.sqrt(np.diag(s2 * np.linalg.inv((J * w[:, None]).T @ J)))
        self.rms = float(np.sqrt(np.mean(e * e)))
        self.n = len(sel)
        self.p_range = (min(r["p2"] for r in sel), max(r["p1"] for r in sel))
        self.t_range = (min(T), max(T))
        return self

    def phi(self, p, t):
        p = min(max(p, self.p_range[0]), self.p_range[1])
        t = min(max(t, self.t_range[0]), self.t_range[1])
        a, b, tau = self.coef
        return (a + b * p) / (1.0 + t / tau)

    def text(self):
        return ("a %.4f (%.4f)  b %+.4f (%.4f)/bar  tau %.1f (%.1f) s" %
                (self.coef[0], self.se[0], self.coef[1], self.se[1], self.coef[2], self.se[2]))


def rms_of(model, sel):
    e = [r["phi"] - model.phi(r["P"], r["t"]) for r in sel]
    return math.sqrt(sum(x * x for x in e) / len(e)) if e else float("nan")


def exponent(model, p, t, gamma=vm.GAMMA_CO2):
    """n of the headspace gas: 1 + (gamma - 1) clamp(phi). model None: the reserve (1.29)."""
    if model is None:
        return 1.29
    phi = min(max(model.phi(p, t), PHI_MIN), PHI_MAX)
    return 1.0 + (gamma - 1.0) * phi


def part_test(rows):
    print("=" * 100)
    print("1. phi = (n - 1) / (1.40 - 1) of the releases of the venting tests")
    print("=" * 100)
    names = sorted({(r["file"], r["name"]) for r in rows})
    print("   tests: " + ", ".join("%d = %s" % (f, n) for f, n in names))
    base = select(rows)
    lin = Linear().fit(base)
    print("\n   Selection of the brief: level releases, 1.5-8 s, P1 > 0.35 bar, both tests, first release kept")
    print("   %-34s n=%2d  %s  rms %.3f" % (lin.label, lin.n, lin.text(), lin.rms))
    variants = [
        ("without the first release", dict(keep_first=False)),
        ("test 0 only", dict(files={0})),
        ("test 1 only", dict(files={1})),
        ("test 0 only, without the first", dict(files={0}, keep_first=False)),
        ("test 1 only, without the first", dict(files={1}, keep_first=False)),
        ("with the level of 0.25 bar", dict(p1_min=0.0)),
        ("with 0.25 bar, without the first", dict(p1_min=0.0, keep_first=False)),
    ]
    print("\n   Robustness (linear):                         phi(1.0 bar, 5.4 s)  n CO2")
    for label, kw in variants:
        m = Linear().fit(select(rows, **kw))
        print("   %-34s n=%2d  %s  rms %.3f   %.3f  %.3f" %
              (label, m.n, m.text(), m.rms, m.phi(1.0, 5.4), exponent(m, 1.0, 5.4)))
    m = Linear().fit(base, weighted=True)
    print("   %-34s n=%2d  %s  rms %.3f   %.3f  %.3f" %
          ("weighted by the reading noise", m.n, m.text(), m.rms, m.phi(1.0, 5.4), exponent(m, 1.0, 5.4)))
    print("   %-34s       %.3f  %.3f" % ("brief (1.286 - 0.228 P - 0.0358 t)", 1.286 - 0.228 - 0.0358 * 5.4,
                                         1 + 0.29 * (1.286 - 0.228 - 0.0358 * 5.4)))

    print("\n   Short releases (0.5 and 1 s) and the level of 0.25 bar: phi per release (not fitted)")
    for r in rows:
        if r["kind"] == "level" and (r["t"] < 1.5 or r["p1"] <= 0.35):
            print("     test %d level %d  t %5.2f s  P %.3f  drop %5.1f mbar  phi %6.2f  sigma(phi) %.2f" %
                  (r["file"], r["level"], r["t"], r["P"], 1000 * (r["p1"] - r["p2"]), r["phi"], r["sigma"]))

    steps = [r for r in rows if r["kind"] == "step"]
    print("\n   Steps between levels (35-62 s): measured phi against the linear fit extrapolated (t clamped and not)")
    a, b, c = lin.coef
    for r in steps:
        print("     test %d level %d  t %5.1f s  P %.3f  phi %.3f   linear clamped %.3f  unclamped %+.3f" %
              (r["file"], r["level"], r["t"], r["P"], r["phi"], lin.phi(r["P"], r["t"]), a + b * r["P"] + c * r["t"]))

    sel_r = select(rows, steps=True)
    rat = Rational().fit(sel_r)
    lv = [r for r in sel_r if r["kind"] == "level"]
    print("\n   %s, levels + steps: n=%d  %s" % (rat.label, rat.n, rat.text()))
    print("     rms: levels %.3f (linear %.3f), steps %.3f (linear clamped %.3f)" %
          (rms_of(rat, lv), rms_of(lin, lv), rms_of(rat, steps), rms_of(lin, steps)))
    for label, kw in (("test 0 only", dict(files={0})), ("test 1 only", dict(files={1})),
                      ("without the first release", dict(keep_first=False)),
                      ("with the level of 0.25 bar", dict(p1_min=0.0))):
        m = Rational().fit(select(rows, steps=True, **kw))
        print("     %-30s n=%2d  %s  phi(1.0, 5.4) %.3f  n %.3f" %
              (label, m.n, m.text(), m.phi(1.0, 5.4), exponent(m, 1.0, 5.4)))
    m = Rational().fit(sel_r, weighted=True)
    print("     %-30s n=%2d  %s  phi(1.0, 5.4) %.3f  n %.3f" %
          ("weighted by the reading noise", m.n, m.text(), m.phi(1.0, 5.4), exponent(m, 1.0, 5.4)))

    print("\n   n of CO2 (gamma 1.29) per pressure and opening (phi clamped to %.1f-%.1f; P and t held at the"
          " edges of the test)" % (PHI_MIN, PHI_MAX))
    opens = (2.0, 4.0, 5.4, 8.0, 20.0)
    print("     %-10s" % "P (bar)" + "".join("   lin %4.1fs" % t for t in opens[:4]) +
          "".join("   rat %4.1fs" % t for t in opens))
    for p in (0.25, 0.5, 1.0, 1.5, 2.0):
        print("     %-10.2f" % p + "".join("   %9.3f" % exponent(lin, p, t) for t in opens[:4]) +
              "".join("   %9.3f" % exponent(rat, p, t) for t in opens))
    print("     test range: P %.2f-%.2f bar, t %.1f-%.1f s (linear); t %.1f-%.1f s (rational)" %
          (lin.p_range[0], lin.p_range[1], lin.t_range[0], lin.t_range[1], rat.t_range[0], rat.t_range[1]))
    variants = {
        "linear, brief selection": lin,
        "linear, without the first": Linear().fit(select(rows, keep_first=False)),
        "linear, test 0": Linear().fit(select(rows, files={0})),
        "linear, test 1": Linear().fit(select(rows, files={1})),
        "linear, weighted": Linear().fit(base, weighted=True),
        "linear, + 0.25 bar, weighted": Linear().fit(select(rows, p1_min=0.0), weighted=True),
        "rational, levels + steps": rat,
        "rational, test 0": Rational().fit(select(rows, steps=True, files={0})),
        "rational, test 1": Rational().fit(select(rows, steps=True, files={1})),
        "rational, + 0.25 bar, weighted": Rational().fit(select(rows, steps=True, p1_min=0.0), weighted=True),
    }
    return lin, rat, variants


# ----- batch replay -----

def num(d, key):
    v = d.get(key)
    try:
        return float(v)
    except (TypeError, ValueError):
        return float("nan")


def ols_ar1(xs, ys):
    """Slope with its standard error, plain and inflated by the lag-1 autocorrelation of the residuals."""
    x = np.array(xs); y = np.array(ys)
    b, a = np.polyfit(x, y, 1)
    e = y - (a + b * x)
    se = math.sqrt(float(e @ e) / (len(x) - 2) / float(np.sum((x - x.mean()) ** 2)))
    rho = float(np.corrcoef(e[:-1], e[1:])[0, 1]) if len(e) > 3 else 0.0
    inflate = math.sqrt((1 + rho) / (1 - rho)) if -1 < rho < 1 else float("nan")
    return b, se, se * inflate, rho


def replay(cold, reliefs, beta, model, p_mode="mid", air=True, hold_p=None, hold_t=None, extra_ms=0.0):
    """Apparent headspace of every logged vent with n from the model (None = the reserve 1.29).

    p_mode: pressure of phi, 'on' (P_on) or 'mid' (mean of P_on and the settled pressure, as the test).
    air: track the air of the filling (air_vref_replay) and use the mixture (flow, Z, gamma); False = pure CO2.
    hold_p / hold_t: phi with the pressure / the time held at this value (the 'only t' / 'only P' variants).
    extra_ms: rise of P_on by the fermentation over this extra time after closing (Part 1)."""
    cold = sorted(cold, key=lambda d: d["Time"])
    by_number = {int(d["ReliefNumber"]): d for d in reliefs}
    per_target = {}
    for d in reliefs:
        patm = d["AtmosphericPressure"]
        per_target.setdefault(round(d["PressureTarget"], 2), []).append(
            (d["AdjustedPressureAfterRelief"] + patm) / (d["PressureOnReliefExtrapolated"] + patm))

    def typical(target):
        key = min(per_target, key=lambda t: abs(t - target))
        return sum(per_target[key]) / len(per_target[key])

    c0 = cold[0]
    t0_k = c0["Temperature"] + 273.15
    p_abs0 = c0["Pressure"] + c0["AtmosphericPressure"]
    p_air_ref = (p_abs0 - ar.vapor_pressure(c0["Temperature"], 0.0, p_abs0)) if air else 0.0
    out = {}
    prev = 0
    for row in cold:
        count = int(row["ReliefCount"])
        for nv in range(prev + 1, count + 1):
            t_k = row["Temperature"] + 273.15
            if nv not in by_number:
                p_air_ref *= typical(row["PressureTarget"])
            else:
                d = by_number[nv]
                patm, t_k = d["AtmosphericPressure"], d["GasTemperature"] + 273.15
                p_on_meas, p_on_ext = d["PressureOnReliefMeasured"], d["PressureOnReliefExtrapolated"]
                p_read, t_open = d["PressureAfterRelief"], d["VentRealSeconds"]
                if extra_ms:
                    rise_ms = d["ValveOpenedMillis"] - d["PressureReachedTargetMillis"]
                    rate = (p_on_meas - d["PressureReachedTarget"]) / rise_ms if rise_ms > 0 else 0.0
                    p_on_ext += max(0.0, rate) * extra_ms
                p_air = p_air_ref * t_k / t0_k
                x_air = min(1.0, p_air / (p_on_ext + patm)) if p_air_ref > 0 else 0.0
                gamma = vm.mixture_gamma(x_air) if x_air > 0 else vm.GAMMA_CO2
                p_phi = p_on_meas if hold_p is None else hold_p
                t_phi = t_open if hold_t is None else hold_t
                if model is None:
                    n = 1.29
                    phi = float("nan")
                else:
                    if p_mode == "mid" and hold_p is None:  # mean of P_on and the settled pressure (2 passes)
                        settled = vm.isothermal_after(p_on_meas, p_read, patm, 1.29)
                        for _ in range(2):
                            n = exponent(model, 0.5 * (p_on_meas + settled), t_phi, gamma)
                            settled = vm.isothermal_after(p_on_meas, p_read, patm, n)
                        p_phi = 0.5 * (p_on_meas + settled)
                    phi = min(max(model.phi(p_phi, t_phi), PHI_MIN), PHI_MAX)
                    n = 1.0 + (gamma - 1.0) * phi
                settled = vm.isothermal_after(p_on_meas, p_read, patm, n)
                p_mean_abs = d["VentMeanPressure"] + patm
                cooling = vm.cooling_factor(p_on_meas + patm, p_mean_abs, n)
                moles = d["VentFlowMols"] * cooling / d["VentCoolingFactor"]
                if x_air > 0:
                    moles *= ar.mix_over_co2(beta, d["VentMeanPressure"], patm, t_k, x_air)
                vh = vm.apparent_headspace(moles, p_on_ext, settled, patm, t_k, x_air)
                out[nv] = dict(vh=vh, n=n, phi=phi, x_air=x_air, p_mean=d["VentMeanPressure"], p_on=p_on_meas,
                               t=t_open, time=d["Time"], d=d)
                p_air_ref *= (settled + patm) / (p_on_ext + patm)
            if p_air_ref > 0 and p_air_ref * t_k / t0_k / (row["Pressure"] + row["AtmosphericPressure"]) < ar.AIR_STOP_FRACTION:
                p_air_ref = 0.0
        prev = max(prev, count)
    return out


def band_line(res, numbers, label):
    vals = []
    for lo, hi in BANDS:
        v = [res[n]["vh"] for n in numbers if lo <= res[n]["p_mean"] < hi]
        vals.append("%6.2f (%3d)" % (statistics.mean(v), len(v)) if v else "      -     ")
    xs = [res[n]["p_mean"] for n in numbers]
    ys = [res[n]["vh"] for n in numbers]
    b, se, se_ar, rho = ols_ar1(xs, ys)
    print("   %-44s %s   %+5.2f +- %.2f (AR1 %.2f, rho %.2f) L/bar" % (label, "  ".join(vals), b, se, se_ar, rho))
    return b


def part_batch(xlsx, lin, rat, variants):
    print("\n" + "=" * 100)
    print("2. Batch replay: %s" % xlsx)
    print("=" * 100)
    cold, reliefs = ar.load(xlsx)
    reliefs.sort(key=lambda d: d["ReliefNumber"])
    k, beta, spread = ar.identify_curve(reliefs)
    print("   %d Relief rows (vents %d-%d), curve from VentFlowConstant: k %.2f s, beta %.4f" %
          (len(reliefs), reliefs[0]["ReliefNumber"], reliefs[-1]["ReliefNumber"], k, beta))
    p_on = [d["PressureOnReliefMeasured"] for d in reliefs]
    t_open = [d["VentRealSeconds"] for d in reliefs]
    print("   P_on %.3f-%.3f bar, opening %.2f-%.2f s (test: P %.2f-%.2f, t %.1f-%.1f)" %
          (min(p_on), max(p_on), min(t_open), max(t_open), lin.p_range[0], lin.p_range[1],
           lin.t_range[0], lin.t_range[1]))

    base_co2 = replay(cold, reliefs, beta, None, air=False)
    worst = max(abs(v["vh"] - v["d"]["HeadSpaceApparent"]) for v in base_co2.values())
    print("   mirror check: reserve n 1.29, pure CO2 vs the logged HeadSpaceApparent: worst %.4f L" % worst)

    after = [n for n in base_co2 if n > FIRST_AIR_VENTS]
    allv = sorted(base_co2)
    head = "   %-44s " % "HeadSpaceApparent (L) per P-mean band" + "  ".join(
        "%4.2f-%4.2f   " % b for b in BANDS) + "  slope vs P-mean"
    for numbers, title in ((after, "vents > %d (as the brief)" % FIRST_AIR_VENTS), (allv, "all logged vents")):
        print("\n   %s, %d vents" % (title, len(numbers)))
        print(head)
        print("   -- pure CO2 (the board's model when the batch ran)")
        band_line(base_co2, numbers, "reserve n 1.29 (log)")
        band_line(replay(cold, reliefs, beta, lin, p_mode="on", air=False), numbers, "linear phi(P_on, t)")
        band_line(replay(cold, reliefs, beta, lin, p_mode="mid", air=False), numbers, "linear phi(P_mid, t)")
        p_med = statistics.median(p_on)
        t_med = statistics.median(t_open)
        band_line(replay(cold, reliefs, beta, lin, air=False, hold_p=p_med), numbers,
                  "linear, t only (P held at %.2f)" % p_med)
        band_line(replay(cold, reliefs, beta, lin, air=False, hold_t=t_med, p_mode="on"), numbers,
                  "linear, P only (t held at %.2f s)" % t_med)
        band_line(replay(cold, reliefs, beta, rat, p_mode="mid", air=False), numbers, "rational phi(P_mid, t)")
        print("   -- with the air of the filling (firmware 07a1890: mixture flow, Z and gamma)")
        band_line(replay(cold, reliefs, beta, None, air=True), numbers, "reserve n 1.29")
        band_line(replay(cold, reliefs, beta, lin, p_mode="mid", air=True), numbers, "linear phi(P_mid, t)")
        band_line(replay(cold, reliefs, beta, rat, p_mode="mid", air=True), numbers, "rational phi(P_mid, t)")

    air_lin = replay(cold, reliefs, beta, lin, p_mode="mid", air=True)
    print("\n   x_air of the vents > %d: %s" % (FIRST_AIR_VENTS, ", ".join(
        "#%d %.1f%%" % (n, 100 * air_lin[n]["x_air"]) for n in after[:1] + after[10:11] + after[40:41] + after[80:81])))
    ns = [air_lin[n]["n"] for n in after]
    print("   n used (linear, with air): %.3f-%.3f, median %.3f" % (min(ns), max(ns), statistics.median(ns)))

    # Plateau of 1.0 bar since 02/12 01:03: the level and its trend
    import datetime as dt
    one = [n for n in after if base_co2[n]["time"] >= dt.datetime(2026, 12, 2, 1, 3)]
    if len(one) > 4:
        for res, label in ((replay(cold, reliefs, beta, None, air=True), "reserve 1.29"), (air_lin, "linear phi")):
            t0 = res[one[0]]["time"]
            b, se, se_ar, _ = ols_ar1([(res[n]["time"] - t0).total_seconds() / 3600 for n in one],
                                      [res[n]["vh"] for n in one])
            print("   1.0 bar plateau since 02/12 01:03 (%d vents), %-12s: mean %.2f L, trend %+.3f +- %.3f L/h" %
                  (len(one), label, statistics.mean(res[n]["vh"] for n in one), b, se_ar))

    # Robustness: every variant of the fit, applied to the batch (with air, phi at P_mid)
    print("\n   Fit variant -> batch (with air, vents > %d)        phi(1.0, 5.4)  n CO2   1.0 bar plateau   slope"
          % FIRST_AIR_VENTS)
    for label, m in variants.items():
        res = replay(cold, reliefs, beta, m, p_mode="mid", air=True)
        b, _, se_ar, _ = ols_ar1([res[n]["p_mean"] for n in after], [res[n]["vh"] for n in after])
        plateau = statistics.mean(res[n]["vh"] for n in one) if len(one) > 4 else float("nan")
        print("   %-46s %6.3f      %.3f    %6.2f L      %+5.2f +- %.2f L/bar" %
              (label, m.phi(1.0, 5.4), exponent(m, 1.0, 5.4), plateau, b, se_ar))

    # ----- 3. diagnostic exponent -----
    print("\n" + "=" * 100)
    print("3. PolytropicEstimatedExponent against the predicted n (linear, with air)")
    print("=" * 100)
    # The estimate logged in row N is of vent N - 1; half of the vents are missing from the sheet, so the
    # prediction is that of vent N - 1 when logged, else that of vent N (the same plateau, P within ~6%).
    pairs = []
    for d in reliefs:
        nv = int(d["ReliefNumber"])
        e = num(d, "PolytropicEstimatedExponent")
        if math.isfinite(e):
            pairs.append((air_lin[nv - 1] if nv - 1 in air_lin else air_lin[nv], e, nv - 1 in air_lin))
    print("   %-11s %5s %7s  %22s  %16s" % ("P band", "count", "paired", "measured median (IQR)", "predicted median"))
    for lo, hi in BANDS:
        v = [(p, e, paired) for p, e, paired in pairs if lo <= p["p_mean"] < hi]
        if not v:
            continue
        es = sorted(e for _, e, _ in v)
        q1, q3 = np.percentile(es, 25), np.percentile(es, 75)
        print("   %4.2f-%4.2f   %5d %7d  %8.3f (%.3f-%.3f)   %8.3f" %
              (lo, hi, len(v), sum(1 for x in v if x[2]), statistics.median(es), q1, q3,
               statistics.median(p["n"] for p, _, _ in v)))
    print("   (vents 1-6 had 60-65% air: gamma of the mixture ~1.35; the parabola also sees the CO2 of the beer)")

    # ----- 4. reading delay -----
    print("\n" + "=" * 100)
    print("4. Reading after closing")
    print("=" * 100)
    delays = [d["PressureAfterReliefMillis"] - d["ValveOpenedMillis"] - 1000 * d["VentRealSeconds"] for d in reliefs]
    print("   batch: PressureAfterReliefMillis - ValveOpenedMillis - VentRealSeconds = %.0f ms median (%.0f-%.0f)" %
          (statistics.median(delays), min(delays), max(delays)))
    print("   (one INA226 conversion of ~35 ms read at the first acquisition after the 400 ms noise window: the"
          " median filter was reset at closing)")
    print("   test: first sample >= 500 ms after closing = median of the conversions from 400 ms on (5-6 at 20 ms):"
          " ~450 ms; not recorded")
    print("   The coefficients belong to the test reading; the batch reading is ~50-100 ms earlier, so its"
          " exponent is a bit higher than the one fitted (unknown amount: no sample is kept between 0.4 and 1 s).")
    for extra in (100.0, 500.0):
        res = replay(cold, reliefs, beta, lin, p_mode="mid", air=True, extra_ms=extra)
        dv = statistics.mean(res[n]["vh"] - air_lin[n]["vh"] for n in after)
        print("   P_on extrapolated %3.0f ms further (rise of the fermentation after closing): headspace %+.3f L" %
              (extra, dv))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--csv", nargs="+", default=DEFAULT_CSVS)
    ap.add_argument("--xlsx", default=DEFAULT_XLSX)
    args = ap.parse_args()
    rows = load_releases(args.csv)
    lin, rat, variants = part_test(rows)
    if args.xlsx and os.path.exists(args.xlsx):
        part_batch(args.xlsx, lin, rat, variants)
    else:
        print("\n(no batch log: %s)" % args.xlsx)
    return 0


if __name__ == "__main__":
    sys.exit(main())
