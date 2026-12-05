"""Redo the venting-test fit outside the board (docs/venting-test.md).

Usage:
  python tests/venting_fit.py venting_test.csv [--test N] [--keep-first] [--settle-mbar 0.3]
  python tests/venting_fit.py --selftest

Reads the CSV of /calibration/venting.csv (';' separated, ',' decimals),
fits the valve + outlet model ("K-beta model") tau(P) = k / psi_eff(P) like the
firmware (tests/vent_model.py mirrors include/VentModel.h; there is no t0: the
opening delay is taken equal to the closing delay) and prints, per test:
k and beta, the residual of each release (in ms and as the equivalent
pressure in mbar), the reduced chi-square (residuals against the expected error
of each reading: mean noise, settling and zero drift; limit 3) with the
chi-squares without each term, the correlation of the residuals with the ones
the P_inf would predict, the drift and the comparison with the firmware's own fit.
The first release of each stage and the first opening after each step (or after the phi
openings) are left out of the fit, as in the firmware (--keep-first keeps them); the phi
openings are not in it. Also fits the post-relief exponent like the firmware and compares it
with the board's: phi = a + b P_close from the phi openings (VentModel::fitExponent, tests
since 05/12/2026; kind "phi", P1 > 0.35 bar); in the tests before, phi = a + b P + c t from
the level releases of 1.5-8 s (P1 > 0.35 bar, not the first of a stage nor right after a step).
--selftest builds a synthetic test (known curve, cooling and noise) and
checks that the fit recovers it.
"""
import argparse
import csv
import math
import random
import statistics
import sys

import vent_model as vm


def number(text):
    text = (text or "").strip().replace(",", ".")
    return float(text) if text else float("nan")


def load(path):
    tests = {}
    with open(path, encoding="utf-8") as f:
        for row in csv.DictReader(f, delimiter=";"):
            t = tests.setdefault(row["test"], {"meta": row, "releases": []})
            t["releases"].append({
                "release": int(row["release"]), "level": int(row["level"]), "kind": row["kind"],
                "requested": number(row["t_requested_s"]), "t": number(row["t_real_s"]),
                "p1": number(row["P1_bar"]), "p_close": number(row["P_close_bar"]), "p2": number(row["P2_bar"]),
                "temp_k": number(row["temp_ferm_K"]),
                "p_inf": number(row.get("Pinf_bar")), "tau": number(row.get("Pinf_tau_s")),
                "amp_mbar": number(row.get("Pinf_amp_mbar")), "wait": number(row.get("wait_s")),
                "end_slope": number(row.get("end_slope_mbar_min")), "temp_end_k": number(row.get("temp_end_K")),
                "noise1": number(row.get("P1_noise_mbar")) / 1000.0,
                "noise2": number(row.get("P2_noise_mbar")) / 1000.0,
                "tamb_end": number(row.get("Tamb_end_C")),
                "fw_sigma_zero_mbar": number(row.get("sigma_zero_mbar")),
                "fw_pinf_pred_ms": number(row.get("pinf_pred_residual_ms")),
                "stage": int(row.get("stage") or 1),
                "close_delay_ms": number(row.get("close_delay_ms")),
                # long waits (docs/venting-test.md, section 6): means 3, 5, 7 min after closing; NAN without them
                "p_3min": number(row.get("P_3min_bar")), "p_5min": number(row.get("P_5min_bar")),
                "p_7min": number(row.get("P_7min_bar")), "slope_7min": number(row.get("slope_7min_mbar_min")),
                "tamb_7min": number(row.get("Tamb_7min_C")), "temp_7min_k": number(row.get("temp_ferm_7min_K")),
            })
    for t in tests.values():
        meta = t["meta"]
        t["has_tamb_end"] = "Tamb_end_C" in meta
        # sigma of the zero slope used by the board (mbar/C; empty without compensation)
        slope_se = number(meta.get("zero_slope_se")) if meta.get("zero_comp") == "on" else 0.0
        previous = None
        for r in t["releases"]:
            # The first release of each stage: its P1 is the start pressure (two stages since 2026-12).
            r["stage_start"] = previous is None or r["stage"] != previous["stage"]
            # The first opening after a step (or after the phi openings): the gas is still recovering from the
            # long step (left out too). A phi opening comes after 7 min of settling: never.
            r["after_step"] = r["kind"] != "phi" and not r["stage_start"] and previous["kind"] != "level"
            if r["kind"] == "phi":
                r["stage_start"] = False
            # The P1 of a release is the P2 of the one before: its P_inf and the ambient at the end of its wait.
            r["p_inf1"] = previous["p_inf"] if previous else float("nan")
            delta = abs(r["tamb_end"] - previous["tamb_end"]) if previous else float("nan")
            r["sigma_zero"] = slope_se * delta / 1000.0 if math.isfinite(slope_se) and math.isfinite(delta) else 0.0
            previous = r
    return tests


KEEP_FIRST = False  # --keep-first: the firmware leaves the first release out of the fit


def fit(releases, volume, patm, co2):
    valid = [r for r in releases
             if r["t"] > 0.2 and r["p2"] > 0.05 and r["p1"] > r["p2"] + 0.001 and r["temp_k"] > 200
             and r["kind"] != "phi" and (KEEP_FIRST or not (r["stage_start"] or r.get("after_step")))]
    measured = sorted(m for m in (vm.release_exponent(r["p1"], r["p_close"], r["p2"], patm, float("nan"))
                                  for r in valid if math.isfinite(r["p_close"])) if math.isfinite(m))
    fallback = statistics.median(measured) if measured else 1.0
    result = vm.fit_venting_test(valid, volume, patm, co2=co2, default_exponent=fallback)
    if result is None:
        return None, valid
    result["p_min"] = min(r["p2"] for r in valid)
    result["p_max"] = max(r["p1"] for r in valid)
    result["fallback_exponent"] = fallback
    return result, valid


CHI_SQUARE_LIMIT = 3.0
# Settling error of each settled reading (VENT_SETTLE_MBAR, provisional): docs/venting-test.md, section 2.
SETTLE_MBAR = 0.3


def summary(result, valid, volume=None, patm=None, co2=False, settle_mbar=None):
    settle = (SETTLE_MBAR if settle_mbar is None else settle_mbar) / 1000.0
    curve = vm.make_curve(result["k"], result["beta"], result["p_min"], result["p_max"])

    def chi2(settle_bar, use_zero):
        if volume is None:
            return float("nan")
        return vm.reduced_chi_square(curve, valid, result["residuals"], result["exponents"], volume, patm, co2,
                                     settle_bar=settle_bar, use_zero=use_zero)

    predicted = [vm.pinf_predicted_residual(curve, r, m, volume, patm, co2, r.get("p_inf1", float("nan")),
                                            r.get("p_inf", float("nan")))
                 if volume is not None else float("nan")
                 for r, m in zip(valid, result["exponents"])]
    shape = [res / r["t"] for r, res in zip(valid, result["residuals"]) if r["t"] >= 4.0]
    short = [res for r, res in zip(valid, result["residuals"]) if r["t"] <= 2.2]
    drifts = []
    short_sd = statistics.stdev(short) if len(short) > 1 else float("nan")
    for level in sorted({r["level"] for r in valid}):
        idx = [i for i, r in enumerate(valid)
               if r["level"] == level and r["kind"] == "level" and abs(r["requested"] - 2.0) < 0.01]
        if len(idx) >= 2:
            drifts.append((result["residuals"][idx[-1]] - result["residuals"][idx[0]]) / 2.0)
    return {
        "shape_rms_pct": 100 * math.sqrt(sum(x * x for x in shape) / len(shape)) if shape else float("nan"),
        "short_sd_ms": 1000 * short_sd,
        "drift_pct": 100 * statistics.mean(drifts) if drifts else float("nan"),
        # Each drift is a difference of two short residuals: sd * sqrt(2) / 2 s per level.
        "drift_se_pct": 100 * short_sd * math.sqrt(2) / 2.0 / math.sqrt(len(drifts)) if drifts else float("nan"),
        "chi2": chi2(settle, True),
        "chi2_white": chi2(0.0, False),
        "chi2_no_settle": chi2(0.0, True),
        "chi2_no_zero": chi2(settle, False),
        "pinf_predicted": predicted,
        "pinf_corr": vm.correlation(result["residuals"], predicted),
        "pinf_n": sum(1 for p in predicted if math.isfinite(p)),
        "settle_mbar": 1000 * settle,
    }


def phi_samples(releases, patm, gamma=vm.GAMMA_AIR):
    """Releases of the fit of phi (VentingTest.cpp phiOfRelease): dicts p1, p2, p_close, t, phi, level. The phi
    openings when the test has them, else the level releases of 1.5-8 s."""
    openings = any(r["kind"] == "phi" for r in releases)
    out = []
    for r in releases:
        if openings and r["kind"] != "phi":
            continue
        if not openings and (r["stage_start"] or r.get("after_step") or r["kind"] != "level"
                             or not (vm.PHI_FIT_MIN_SECONDS <= r["t"] <= vm.PHI_FIT_MAX_SECONDS)):
            continue
        if not (r["p1"] > vm.PHI_FIT_MIN_P1 and math.isfinite(r["p_close"]) and r["p1"] > r["p2"] + 0.001):
            continue
        n = vm.raw_release_exponent(r["p1"], r["p_close"], r["p2"], patm)
        if math.isfinite(n):
            out.append({"p1": r["p1"], "p2": r["p2"], "p_close": r["p_close"], "t": r["t"],
                        "phi": (n - 1.0) / (gamma - 1.0), "level": r["level"], "opening": openings})
    return out


def phi_report(test, patm):
    samples = phi_samples(test["releases"], patm)
    openings = bool(samples) and samples[0]["opening"]
    levels = {s["level"] for s in samples}
    pressure = (lambda s: s["p_close"]) if openings else (lambda s: 0.5 * (s["p1"] + s["p2"]))
    span = max(map(pressure, samples)) - min(map(pressure, samples)) if samples else 0.0
    minimum = vm.PHI_FIT_MIN_COUNT if openings else vm.PHI_FIT_MIN_COUNT_OLD
    enough = len(samples) >= minimum and len(levels) >= vm.PHI_FIT_MIN_LEVELS and span >= vm.PHI_FIT_MIN_SPAN
    f = (vm.fit_exponent_pressure(samples) if openings else vm.fit_exponent(samples)) if enough else None
    if f is None:
        print("post-relief exponent: not fitted (%d releases from %d levels over %.2f bar)" % (len(samples), len(levels), span))
        return
    if openings:
        print("post-relief exponent phi = %.4f %+.4f P_close (se %.4f / %.4f, rms %.3f, %d phi openings, P %.2f-%.2f bar)"
              % (f["a"], f["b"], f["se_a"], f["se_b"], f["rms"], f["count"], f["p_min"], f["p_max"]))
    else:
        print("post-relief exponent phi = %.4f %+.4f P %+.4f t (se %.4f / %.4f / %.4f, rms %.3f, %d releases, "
              "P %.2f-%.2f bar, t %.1f-%.1f s)" % (f["a"], f["b"], f["c"], f["se_a"], f["se_b"], f["se_c"], f["rms"],
                                                   f["count"], f["p_min"], f["p_max"], f["t_min"], f["t_max"]))
    print("  n of CO2 at 0.5 / 1.0 / 1.5 / 2.0 bar, 5 s: " + " / ".join(
        "%.3f" % vm.exponent_at(f, vm.GAMMA_CO2, p, 5.0, 1.29)[0] for p in (0.5, 1.0, 1.5, 2.0)))
    delays = [r["close_delay_ms"] for r in test["releases"] if math.isfinite(r["close_delay_ms"])]
    if delays:
        print("  P_close read %.0f ms after closing (median; %.0f-%.0f)" % (statistics.median(delays), min(delays), max(delays)))
    meta = test["meta"]
    fw = [number(meta.get(k)) for k in ("phi_a", "phi_b_per_bar", "phi_c_per_s")]
    if all(math.isfinite(x) for x in fw):
        print("  firmware: phi %.4f %+.4f P %+.4f t (%s releases); difference %.1e / %.1e / %.1e"
              % (fw[0], fw[1], fw[2], meta.get("phi_count", "?"), fw[0] - f["a"], fw[1] - f["b"], fw[2] - f["c"]))


def report(name, test):
    meta = test["meta"]
    volume, patm, co2 = number(meta["volume_L"]), number(meta["patm_bar"]), meta["gas"] == "CO2"
    result, valid = fit(test["releases"], volume, patm, co2)
    print(f"\n=== test {name}: {meta['date_time']} {meta['label']} {meta['gas']} {volume:.2f} L, "
          f"Patm {patm:.5f} bar ({meta['patm_source']}), {len(valid)} valid releases ===")
    if result is None:
        print("fit failed (too few releases)")
        return
    curve = vm.make_curve(result["k"], result["beta"], result["p_min"], result["p_max"])
    print("tau(P) = k / psi_eff(P): k %.3f s, beta %.4f (100 L air, 20 C), %.2f-%.2f bar"
          % (result["k"], result["beta"], result["p_min"], result["p_max"]))
    if result["beta"] >= 0.99 * vm.BETA_MAX or result["beta"] <= 1.01 * vm.BETA_MIN:
        print("WARNING: beta at the search limit: k and beta are poorly determined, tau valid only inside the tested range")
    print("exponent of the releases without P_close: %.3f" % result["fallback_exponent"])
    if not test["has_tamb_end"]:
        print("WARNING: no Tamb_end_C column (CSV of an older firmware): sigma_zero = 0")
    elif meta.get("zero_comp") != "on":
        print("WARNING: zero not compensated: sigma_zero = 0 (the chi-square includes the uncompensated drift)")
    s = summary(result, valid, volume, patm, co2)
    print("reduced chi-square %.2f%s (settling %.2f mbar per reading); shape residual %.3f%% rms (>= 4 s); "
          "residual sd of the releases <= 2 s %.1f ms; drift %+.3f%% +- %.3f%%"
          % (s["chi2"], " (ABOVE %.0f)" % CHI_SQUARE_LIMIT
             if s["chi2"] > CHI_SQUARE_LIMIT else "", s["settle_mbar"], s["shape_rms_pct"], s["short_sd_ms"],
             s["drift_pct"], s["drift_se_pct"]))
    print("chi-square white (mean noise and timing only) %.2f, without settling %.2f, without zero %.2f; "
          "correlation of the residual with the one predicted by P_inf %.2f (%d releases)"
          % (s["chi2_white"], s["chi2_no_settle"], s["chi2_no_zero"], s["pinf_corr"], s["pinf_n"]))
    print(" rel lvl kind   t_req   t_real      P1     P2   exp  resid_ms resid_mbar  noise1  noise2  zero (mbar) Pinf_pred_ms")
    for r, res, m, pred in zip(valid, result["residuals"], result["exponents"], s["pinf_predicted"]):
        _, s2 = vm.release_sensitivities(curve, volume, r["temp_k"], r["p1"], r["p2"], patm, m, co2)
        print("%4d %3d %-5s %6.2f %8.4f %7.4f %6.4f %5.3f %8.1f %10.3f %7.3f %7.3f %7.3f %10.1f"
              % (r["release"], r["level"], r["kind"], r["requested"], r["t"], r["p1"], r["p2"], m,
                 1000 * res, 1000 * res / s2, 1000 * r.get("noise1", float("nan")), 1000 * r.get("noise2", float("nan")),
                 1000 * r.get("sigma_zero", 0.0), 1000 * pred))
    fw_pred = [(r["fw_pinf_pred_ms"], 1000 * p) for r, p in zip(valid, s["pinf_predicted"])
               if math.isfinite(r.get("fw_pinf_pred_ms", float("nan"))) and math.isfinite(p)]
    fw_zero = [(r["fw_sigma_zero_mbar"], 1000 * r["sigma_zero"]) for r in valid
               if math.isfinite(r.get("fw_sigma_zero_mbar", float("nan")))]
    if fw_pred or fw_zero:
        print("firmware against the script: P_inf prediction max diff %.2f ms, sigma_zero max diff %.4f mbar"
              % (max((abs(a - b) for a, b in fw_pred), default=float("nan")),
                 max((abs(a - b) for a, b in fw_zero), default=float("nan"))))
    extrapolated = [(r, 1000 * (r["p_inf"] - r["p2"])) for r in valid if math.isfinite(r["p_inf"])]
    if extrapolated:
        print("P_inf (extrapolated by the firmware from the recovery of each wait) minus the P2 read, mbar: mean %+.2f, by wait:"
              % statistics.mean(d for _, d in extrapolated))
        print("  " + " ".join("%d:%+.1f(tau %.0f)" % (r["release"], d, r["tau"]) for r, d in extrapolated))
    slopes = [(r["release"], r["end_slope"]) for r in valid if math.isfinite(r["end_slope"])]
    if slopes:
        print("slope of the last 60 s of each wait, mbar/min (negative = falling: a leak, or the gas still cooling at ~10 mbar/K):")
        print("  " + " ".join("%d:%+.2f" % x for x in slopes))
    print("firmware: chi-square %s (white %s, without settling %s, without zero %s; P_inf correlation %s), "
          "drift %s +- %s %%"
          % (meta.get("chi2_reduced", ""), meta.get("chi2_reduced_white", "-"), meta.get("chi2_no_settle", "-"),
             meta.get("chi2_no_zero", "-"), meta.get("pinf_residual_corr", "-"), meta["drift_pct"],
             meta["drift_se_pct"]))
    fw = [number(meta.get(k)) for k in ("fit_K_s", "fit_beta")]
    if all(math.isfinite(x) for x in fw):
        fw_curve = vm.make_curve(fw[0], fw[1], result["p_min"], result["p_max"])
        diffs = [100 * (vm.tau_ref(fw_curve, p, patm) / vm.tau_ref(curve, p, patm) - 1) for p in (1.8, 1.2, 0.8)]
        print("firmware fit: k %.3f, beta %.4f; tau differs %+.4f / %+.4f / %+.4f %% at 1.8 / 1.2 / 0.8 bar"
              % (fw[0], fw[1], *diffs))
    for p in (0.5, 1.0, 1.9):
        print("  %.1f bar: tau %.2f s (100 L air), CO2/air %.4f" % (p, vm.tau_ref(curve, p, patm),
                                                                   vm.co2_air_ratio(curve["beta"], p, patm)))
    phi_report(test, patm)


def selftest():
    """Synthetic test: known curve, cooling exponent 1.35, noise 0.15 mbar on each settled
    pressure (the P2 of a release is the P1 of the next), 0.5 mbar on P_close, 2 ms on t."""
    random.seed(1)
    truth = vm.make_curve(82.0, 0.9, 0.0, 3.0)
    volume, patm, temp_k, exponent = 129.6, 0.928573, 293.15, 1.35

    def release(p1, seconds):
        # Integrate t(P2) = k S exactly as the model, solving for P2 by bisection.
        lo, hi = 0.0, p1
        for _ in range(60):
            mid = 0.5 * (lo + hi)
            t = truth["k"] * vm.release_integral(volume, temp_k, p1, mid, patm, exponent, False, truth["beta"])
            lo, hi = (lo, mid) if t < seconds else (mid, hi)
        p2 = 0.5 * (lo + hi)
        p_close = (p1 + patm) * ((p2 + patm) / (p1 + patm)) ** exponent - patm
        return p2, p_close

    releases, p, n = [], 1.9, 0
    noise = random.gauss(0, 0.00015)  # reading of the current settled pressure
    for level, target in enumerate([1.5, 1.1, 0.8, 0.5, 0.25, None]):
        for d in (2, 0.5, 8, 1, 4, 2):
            p2, pc = release(p, d)
            n += 1
            next_noise = random.gauss(0, 0.00015)
            releases.append({"release": n, "level": level + 1, "kind": "level", "requested": d,
                             "t": d + random.gauss(0, 0.002), "p1": p + noise,
                             "p_close": pc + random.gauss(0, 0.0005), "p2": p2 + next_noise, "temp_k": temp_k,
                             "noise1": 0.00015, "noise2": 0.00015})
            p, noise = p2, next_noise
        if target is None:
            break
        lo, hi = 1.0, 200.0
        for _ in range(50):
            mid = 0.5 * (lo + hi)
            lo, hi = (mid, hi) if release(p, mid)[0] > target else (lo, mid)
        p2, pc = release(p, hi)
        n += 1
        next_noise = random.gauss(0, 0.00015)
        releases.append({"release": n, "level": level + 1, "kind": "step", "requested": hi, "t": hi,
                         "p1": p + noise, "p_close": pc, "p2": p2 + next_noise, "temp_k": temp_k,
                         "noise1": 0.00015, "noise2": 0.00015})
        p, noise = p2, next_noise
    previous = None
    for r in releases:
        r["stage"] = 1
        r["stage_start"] = previous is None
        previous = r
    result, valid = fit(releases, volume, patm, False)
    curve = vm.make_curve(result["k"], result["beta"], 0.0, 3.0)
    errors = [100 * (vm.tau_ref(curve, q, patm) / vm.tau_ref(truth, q, patm) - 1) for q in (1.8, 1.2, 0.8, 0.5, 0.3)]
    # No recovery and no settling error in the synthetic test: only the reading noise.
    s = summary(result, valid, volume, patm, False, settle_mbar=0.0)
    print(f"selftest: {len(valid)} releases from 1.9 to {p:.2f} bar (the first one is left out); "
          f"tau error at 1.8/1.2/0.8/0.5/0.3 bar: " + " / ".join(f"{e:+.3f}%" for e in errors) +
          f"; shape {s['shape_rms_pct']:.3f}% rms; "
          f"drift {s['drift_pct']:+.3f}% +- {s['drift_se_pct']:.3f}%; reduced chi-square {s['chi2']:.2f}")
    # A constant exponent of 1.35 in air: phi = 0.875 everywhere (the fit of the tests before and the pressure-only one).
    samples = phi_samples(releases, patm)
    f = vm.fit_exponent(samples)
    phi_mid = f["a"] + f["b"] * 1.0 + f["c"] * 4.0 if f else float("nan")
    print("selftest phi: %.4f %+.4f P %+.4f t (%d releases); at 1.0 bar, 4 s: %.3f (truth 0.875)"
          % (f["a"], f["b"], f["c"], f["count"], phi_mid) if f else "selftest phi: not fitted")
    g = vm.fit_exponent_pressure(samples)
    phi_close = g["a"] + g["b"] * 1.0 if g else float("nan")
    n_close = vm.post_relief_exponent(g, vm.GAMMA_AIR, 1.0, 0.95, 4.0, patm, 1.29)[0] if g else float("nan")
    print("selftest phi(P_close): %.4f %+.4f P; at 1.0 bar: %.3f (truth 0.875), n %.3f (truth 1.350)"
          % (g["a"], g["b"], phi_close, n_close) if g else "selftest phi(P_close): not fitted")
    ok = (max(abs(e) for e in errors) < 0.6 and 0.3 < s["chi2"] < CHI_SQUARE_LIMIT and abs(phi_mid - 0.875) < 0.05
          and abs(phi_close - 0.875) < 0.05 and abs(n_close - 1.35) < 0.02)
    print("RESULT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


def main():
    global KEEP_FIRST, SETTLE_MBAR
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("csv", nargs="?")
    parser.add_argument("--test", help="test number in the CSV (default: all)")
    parser.add_argument("--keep-first", action="store_true", help="keep the first release in the fit (the firmware leaves it out)")
    parser.add_argument("--settle-mbar", type=float, default=SETTLE_MBAR,
                        help="settling error of each settled reading in the chi-square (default %.2f)" % SETTLE_MBAR)
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    KEEP_FIRST = args.keep_first
    SETTLE_MBAR = args.settle_mbar
    if args.selftest:
        return selftest()
    if not args.csv:
        parser.error("give the CSV file or --selftest")
    tests = load(args.csv)
    for name, test in tests.items():
        if args.test is None or args.test == name:
            report(name, test)
    return 0


if __name__ == "__main__":
    sys.exit(main())
