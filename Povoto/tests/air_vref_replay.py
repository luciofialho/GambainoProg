"""Replay of a batch log with the proposed CO2 accounting changes (analysis only, no firmware).

Reads the Cold and Relief sheets of a Google log saved as .xlsx (header rows repeated at the
reboots are skipped) and compares, at the end of the log:

  * the current model (the board's SG re-evaluated with another OG);
  * the board's totals divided by a constant reference volume (with the board's initial
    dissolved CO2, and with it set to zero);
  * the proposed model: partial pressure of the air in the headspace (Henry on p_CO2, the vent
    counted with the flow of the air/CO2 mixture, only the CO2 counted as produced), the produced
    CO2 accumulated in mol (N) and divided by a reference volume V_ref.

Also prints the air fraction vent by vent, the apparent headspace of the first vents with the
mixture flow, the initial dissolved CO2, and the apparent headspace per pressure plateau (the
data of a "suggested volume").

Model choices (see the analysis that came with this script):
  * air at the start: P_air = P_abs(start) - p_vapor(T_start), the headspace all air plus vapor;
    it follows the gas temperature (constant moles, constant volume) and each vent multiplies it
    by P_after_settled / P_on (absolute): the vent takes the same fraction of every gas;
  * vapor stays as in the firmware (counted with the CO2 flow, fraction y discounted): only the
    air enters the mixture, so late in the batch nothing changes;
  * mixture: M and gamma by mole fraction (cv weighted), Z only on the CO2 part;
  * vents missing from the Relief sheet: the drop ratio is the mean of the logged vents at the
    same target pressure, and the CO2 of the gap is shared equally among its vents.

Run:  python tests/air_vref_replay.py ["D:/Downloads/001 (3).xlsx"] [--og 1.046] [--vref 40.7]
Needs openpyxl.
"""
import argparse
import datetime as dt
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import extract_bench as xb  # noqa: E402
import vent_model as vm  # noqa: E402

KH_298 = 0.0334  # mol/(L atm), as CO2DissolvedMols()
BAR_TO_ATM = 0.986923
HENRY_WINDOW_S = 30 * 60
AIR_STOP_FRACTION = 1e-3


# ----- log -----

def load(path):
    import openpyxl
    wb = openpyxl.load_workbook(path, read_only=True, data_only=True)
    out = {}
    for name in ("Cold", "Relief"):
        rows, header = [], None
        for r in wb[name].iter_rows(values_only=True):
            if len(r) > 1 and r[1] == "FMT":
                header = r  # first line and again after each reboot
                continue
            if header is None or not isinstance(r[0], dt.datetime):
                continue
            d = {h: v for h, v in zip(header[1:], r[1:]) if h}
            d["Time"] = r[0]
            rows.append(d)
        out[name] = rows
    return out["Cold"], out["Relief"]


# ----- physics -----

def vapor_pressure(t_c, abv, p_abs):
    return vm.vent_vapor_fraction(t_c, abv or 0.0, p_abs) * p_abs


def henry_per_liter(p_co2_bar, t_c, sg):
    """CO2DissolvedMols() per liter, for a given CO2 partial pressure (bar)."""
    if not p_co2_bar > 0:
        return 0.0
    tk = t_c + 273.15
    kh = KH_298 * math.exp(2400.0 * (1.0 / tk - 1.0 / 298.15))
    corr = min(1.0, max(0.5, 1.0 - (sg - 1.0) * 1000.0 * 0.0015))
    return kh * p_co2_bar * BAR_TO_ATM * corr


def mix_over_co2(beta, p_gauge, patm, t_k, x_air):
    """Molar flow of the air/CO2 mixture over the flow the model gives for CO2 (same P, T, time):
    VentModel::co2FlowConstant with and without the air fraction (the level and k cancel)."""
    curve = vm.make_curve(1.0, beta)
    return (vm.co2_flow_constant(curve, 1.0, p_gauge, patm, t_k, x_air) /
            vm.co2_flow_constant(curve, 1.0, p_gauge, patm, t_k))


def apparent_headspace(moles, p_on_g, p_after_g, patm, t_k, x_air):
    return vm.apparent_headspace(moles, p_on_g, p_after_g, patm, t_k, x_air)


def identify_curve(reliefs):
    """k and beta from the logged VentFlowConstant (k = flow constant with k = 1 / logged one)."""
    def ks(beta):
        c = vm.make_curve(1.0, beta)
        return [vm.co2_flow_constant(c, 1.0, d["VentMeanPressure"], d["AtmosphericPressure"],
                                     d["GasTemperature"] + 273.15) * d["FlowLevelFactor"] / d["VentFlowConstant"]
                for d in reliefs]

    def spread(beta):
        v = ks(beta)
        m = sum(v) / len(v)
        return math.sqrt(sum((x - m) ** 2 for x in v) / len(v)) / m
    lo, hi = math.log(0.05), math.log(5.0)
    g = (math.sqrt(5) - 1) / 2
    for _ in range(60):
        a, b = hi - g * (hi - lo), lo + g * (hi - lo)
        if spread(math.exp(a)) < spread(math.exp(b)):
            hi = b
        else:
            lo = a
    beta = math.exp(0.5 * (lo + hi))
    v = ks(beta)
    return sum(v) / len(v), beta, spread(beta)


# ----- statistics -----

def ols(xs, ys):
    n = len(xs)
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    b = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx
    res = [y - my - b * (x - mx) for x, y in zip(xs, ys)]
    s2 = sum(r * r for r in res) / (n - 2)
    return my, b, math.sqrt(s2 / sxx), math.sqrt(s2)


def plateau(rows, key, label, fmt_volume):
    if len(rows) < 4:
        return
    t0 = rows[0]["Time"]
    xs = [(r["Time"] - t0).total_seconds() / 3600.0 for r in rows]
    ys = [r[key] for r in rows]
    mean, slope, slope_se, sd = ols(xs, ys)
    hours = {}
    for x, y in zip(xs, ys):
        hours.setdefault(int(x), []).append(y)
    hm = [sum(v) / len(v) for v in hours.values()]
    se_h = (math.sqrt(sum((h - sum(hm) / len(hm)) ** 2 for h in hm) / (len(hm) - 1) / len(hm))
            if len(hm) > 1 else float("nan"))
    print("  %-34s n=%3d  %4.1f h  mean %6.2f L  sd %4.2f  SE(vents) %4.2f  SE(hours, %d) %4.2f  "
          "slope %+6.3f +- %5.3f L/h  -> V %5.2f L"
          % (label, len(rows), xs[-1], mean, sd, sd / math.sqrt(len(rows)), len(hm), se_h,
             slope, slope_se, fmt_volume - mean))
    return mean


def end_values(times, values, t_end, extra):
    """Value at the last row and extrapolated (last 3 h line) to the extra times."""
    pts = [(t, v) for t, v in zip(times, values) if (t_end - t).total_seconds() <= 3 * 3600]
    xs = [(t - t_end).total_seconds() / 3600.0 for t, _ in pts]
    _, b, _, _ = ols(xs, [v for _, v in pts])
    last = values[-1]
    return [last] + [last + b * (t - t_end).total_seconds() / 3600.0 for t in extra]


# ----- replay -----

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("xlsx", nargs="?", default="D:/Downloads/001 (3).xlsx")
    ap.add_argument("--og", type=float, default=1.046, help="OG for the comparison")
    ap.add_argument("--board-og", type=float, default=None, help="OG of the board in the log (default: first SG)")
    ap.add_argument("--vref", type=float, default=40.7, help="reference beer volume (L)")
    ap.add_argument("--air-start", choices=("start", "patm"), default="start",
                    help="start: P_abs(start) - p_vapor; patm: Patm(start) - p_vapor")
    args = ap.parse_args()

    cold, reliefs = load(args.xlsx)
    cold.sort(key=lambda d: d["Time"])
    by_number = {int(d["ReliefNumber"]): d for d in reliefs}
    fmt_volume = cold[0]["HeadSpaceVolume"] + cold[0]["BeerVolume"]
    board_og = args.board_og or cold[0]["SG"]
    k, beta, spread = identify_curve(reliefs)
    print("Log: %d Cold rows (%s .. %s), %d Relief rows (vents %d..%d); FMTVolume %.2f L, board OG %.3f"
          % (len(cold), cold[0]["Time"], cold[-1]["Time"], len(reliefs), min(by_number), max(by_number),
             fmt_volume, board_og))
    print("Flow curve from VentFlowConstant: k %.2f s, beta %.3f (spread of k %.1e)" % (k, beta, spread))

    # Validation: the mirror reproduces the logged apparent headspace with pure CO2.
    worst = max(abs(apparent_headspace(d["VentFlowMols"], d["PressureOnReliefExtrapolated"],
                                       d["AdjustedPressureAfterRelief"], d["AtmosphericPressure"],
                                       d["GasTemperature"] + 273.15, 0.0) - d["HeadSpaceApparent"])
                for d in reliefs)
    print("Apparent headspace mirror (x_air = 0) vs log: worst %.4f L" % worst)

    # Mean drop ratio and vapor fraction of the logged vents per target, for the missing vents.
    per_target = {}
    for d in reliefs:
        r = ((d["AdjustedPressureAfterRelief"] + d["AtmosphericPressure"]) /
             (d["PressureOnReliefExtrapolated"] + d["AtmosphericPressure"]))
        per_target.setdefault(round(d["PressureTarget"], 2), []).append((r, d["VentVaporFraction"], d))

    def typical(target):
        key = min(per_target, key=lambda t: abs(t - target))
        v = per_target[key]
        return sum(x[0] for x in v) / len(v), sum(x[1] for x in v) / len(v), v[len(v) // 2][2]

    # ----- air partial pressure, vent by vent -----
    c0 = cold[0]
    t0_k = c0["Temperature"] + 273.15
    p_abs0 = c0["Pressure"] + c0["AtmosphericPressure"]
    pv0 = vapor_pressure(c0["Temperature"], 0.0, p_abs0)
    p_air_ref = (p_abs0 if args.air_start == "start" else c0["AtmosphericPressure"]) - pv0  # at T0
    p_air_ref0 = p_air_ref
    vents = []  # per vent: number, x_air, ratio, y, logged CO2, new CO2 (A), non-vapor (B), air
    prev_count, prev_ej = 0, 0.0
    vents_until_row = []
    air_until_row = []
    for row in cold:
        count = int(row["ReliefCount"])
        if count > prev_count:
            missing = [n for n in range(prev_count + 1, count + 1) if n not in by_number]
            logged_ej = sum(by_number[n]["EjectedMolsAtLog"] for n in range(prev_count + 1, count + 1)
                            if n in by_number)
            share = (row["CO2MolsEjected"] - prev_ej - logged_ej) / len(missing) if missing else 0.0
            for n in range(prev_count + 1, count + 1):
                t_k = row["Temperature"] + 273.15
                if n in by_number:
                    d = by_number[n]
                    patm = d["AtmosphericPressure"]
                    ratio = ((d["AdjustedPressureAfterRelief"] + patm) /
                             (d["PressureOnReliefExtrapolated"] + patm))
                    y, n_log, n_flow = d["VentVaporFraction"], d["EjectedMolsAtLog"], d["VentFlowMols"]
                    p_on_abs = d["PressureOnReliefExtrapolated"] + patm
                    p_mean_g, t_k = d["VentMeanPressure"], d["GasTemperature"] + 273.15
                else:
                    ratio, y, ref = typical(row["PressureTarget"])
                    patm = row["AtmosphericPressure"]
                    n_log, n_flow = share, share / (1.0 - y)
                    p_on_abs = ref["PressureOnReliefExtrapolated"] + patm
                    p_mean_g = ref["VentMeanPressure"]
                p_air = p_air_ref * t_k / t0_k
                x_air = min(1.0, p_air / p_on_abs) if p_air_ref > 0 else 0.0
                n_mix = n_flow * mix_over_co2(beta, p_mean_g, patm, t_k, x_air)
                vents.append(dict(n=n, time=row["Time"], logged=n in by_number, x_air=x_air, ratio=ratio,
                                  y=y, n_log=n_log, n_flow=n_flow, n_mix=n_mix,
                                  co2_new=n_mix * (1.0 - y - x_air), nonvapor=n_mix * (1.0 - y),
                                  air=n_mix * x_air))
                p_air_ref *= ratio
                if x_air < AIR_STOP_FRACTION:
                    p_air_ref = 0.0  # tracking stops
            prev_count, prev_ej = count, row["CO2MolsEjected"]
        vents_until_row.append(len(vents))
        air_until_row.append(p_air_ref)

    # ----- totals per Cold row -----
    henry_board, henry_air_bv, henry_air_ref = [], [], []
    hs_a, ej_a, ej_b = [], [], []
    corr_a = corr_b = 0.0
    j = 0
    for i, row in enumerate(cold):
        while j < vents_until_row[i]:
            v = vents[j]
            corr_a += v["co2_new"] - v["n_log"]
            corr_b += v["nonvapor"] - v["n_log"]
            j += 1
        t_c, t_k = row["Temperature"], row["Temperature"] + 273.15
        p_abs = row["Pressure"] + row["AtmosphericPressure"]
        pv = vapor_pressure(t_c, row["ABV"], p_abs)
        p_air = air_until_row[i] * t_k / t0_k
        p_co2 = max(0.0, p_abs - pv - p_air)
        hl_board = henry_per_liter(p_abs - pv, t_c, row["SG"])
        hl_air = henry_per_liter(p_co2, t_c, row["SG"])
        henry_board.append(hl_board * row["BeerVolume"])
        henry_air_bv.append(hl_air * row["BeerVolume"])
        henry_air_ref.append(hl_air * args.vref)
        hs_a.append(row["HeadSpaceVolume"] * p_co2 / (vm.co2_z(p_co2 + 1e-9, t_k) * vm.R * t_k))
        ej_a.append(row["CO2MolsEjected"] + corr_a)
        ej_b.append(row["CO2MolsEjected"] + corr_b)

    def mean30(values):
        out, start = [], 0
        for i, row in enumerate(cold):
            while (row["Time"] - cold[start]["Time"]).total_seconds() >= HENRY_WINDOW_S:
                start += 1
            w = values[start:i + 1]
            out.append(sum(w) / len(w))
        return out
    d_board, d_air_bv, d_air_ref = mean30(henry_board), mean30(henry_air_bv), mean30(henry_air_ref)
    worst_d = max(abs(a - r["CO2MolsSol"]) for a, r in zip(d_board, cold))
    print("Henry mirror (30-min mean, pure CO2, logged volume) vs CO2MolsSol: worst %.3f mol" % worst_d)

    tot_log = [r["CO2MolsEjected"] + r["HeadSpaceCO2Mols"] + r["CO2MolsSol"] for r in cold]
    tot_a = [e + h + d for e, h, d in zip(ej_a, hs_a, d_air_ref)]
    tot_b = [e + r["HeadSpaceCO2Mols"] + d for e, r, d in zip(ej_b, cold, d_air_ref)]
    tot_a_bv = [e + h + d for e, h, d in zip(ej_a, hs_a, d_air_bv)]

    # ----- 1. air fraction -----
    print("\n1. Air in the headspace (P_air start %.4f bar at %.2f C; %s)"
          % (p_air_ref0, c0["Temperature"], args.air_start))
    print("   vent  time              x_air   P_after/P_on  VentFlowMols  mix/CO2  CO2 log   CO2 new   air")
    for v in vents[:6]:
        print("   %4d  %s  %6.3f   %.5f      %.5f      %.4f  %.5f  %.5f  %.5f"
              % (v["n"], v["time"].strftime("%d/%m %H:%M"), v["x_air"], v["ratio"], v["n_flow"],
                 v["n_mix"] / v["n_flow"], v["n_log"], v["co2_new"], v["air"]))
    marks = [v for v in vents if v["n"] in (7, 25, 50, 100, 150, 200, 230, 231, 260, 300, 350)]
    for v in marks:
        print("   %4d  %s  %8.5f %s" % (v["n"], v["time"].strftime("%d/%m %H:%M"), v["x_air"],
                                       "" if v["logged"] else "(not in the Relief sheet: modelled)"))
    for limit in (0.01, 0.001):
        first = next((v for v in vents if v["x_air"] < limit), None)
        if first:
            print("   x_air < %.1f%% from vent %d (%s)" % (100 * limit, first["n"], first["time"].strftime("%d/%m %H:%M")))
    air_out = sum(v["air"] for v in vents)
    vh = sum(r["HeadSpaceVolume"] for r in cold[-60:]) / 60
    print("   air vented by the mixture flow: %.3f mol; air at the start in %.2f L (applied headspace at the end): %.3f mol"
          % (air_out, vh, p_air_ref0 * vh / (vm.R * t0_k)))

    # ----- 2. apparent headspace of the first vents -----
    print("\n2. Apparent headspace, vents with air (logged = pure CO2; mixture = flow and Z of the mixture)")
    for v in vents[:6]:
        d = by_number[v["n"]]
        t_k = d["GasTemperature"] + 273.15
        mixed = apparent_headspace(v["n_mix"], d["PressureOnReliefExtrapolated"], d["AdjustedPressureAfterRelief"],
                                   d["AtmosphericPressure"], t_k, v["x_air"])
        print("   vent %d  x_air %.3f  logged %6.3f L  mixture %6.3f L" % (v["n"], v["x_air"], d["HeadSpaceApparent"], mixed))

    print("\n   Apparent headspace per plateau (logged vents with check ok and no task; air correction applied):")
    ok = [d for d in reliefs if d.get("ReliefCheck") == "ok"]
    for d in ok:
        v = next(x for x in vents if x["n"] == int(d["ReliefNumber"]))
        d["VhMix"] = apparent_headspace(v["n_mix"], d["PressureOnReliefExtrapolated"],
                                        d["AdjustedPressureAfterRelief"], d["AtmosphericPressure"],
                                        d["GasTemperature"] + 273.15, v["x_air"])
    first_day = [d for d in ok if d["ReliefNumber"] <= 6]
    half = [d for d in ok if d["PressureTarget"] == 0.5 and d["ReliefNumber"] > 6]
    one = [d for d in ok if d["PressureTarget"] == 1.0 and d["Time"] >= dt.datetime(2026, 12, 2, 1, 3)]
    plateau(first_day, "VhMix", "0.5 bar, 30/11 vents 1-6 (air)", fmt_volume)
    v_half = plateau(half, "VhMix", "0.5 bar, 01/12 from vent 231", fmt_volume)
    v_one = plateau(one, "VhMix", "1.0 bar, 02/12 from 01:03", fmt_volume)

    # ----- 3. initial dissolved CO2 -----
    print("\n3. Dissolved CO2 at the first row (%s, %.4f bar, %.2f C)" % (c0["Time"], c0["Pressure"], c0["Temperature"]))
    print("   board (pure CO2): %.3f mol;  with P_air (%s): %.3f mol;  with P_air = Patm - p_vapor: %.3f mol"
          % (c0["CO2MolsSol"], args.air_start, d_air_bv[0],
             henry_per_liter(max(0.0, c0["Pressure"]), c0["Temperature"], c0["SG"]) * c0["BeerVolume"]))

    # ----- 4. SG -----
    times = [r["Time"] for r in cold]
    t_end = times[-1]
    extra = [t_end.replace(hour=h, minute=m, second=0) for h, m in ((10, 22), (11, 50), (13, 24))]
    og = args.og

    def sg_of(per_liter):
        return [xb.fermentation_state(og, c)["sg"] for c in per_liter]

    c_board = [xb.co2_for_sg(board_og, r["SG"]) for r in cold]
    integ, acc = [0.0], 0.0
    for i in range(1, len(cold)):
        acc += (tot_log[i] - tot_log[i - 1]) / cold[i - 1]["BeerVolume"]
        integ.append(acc)
    integ_air, acc = [0.0], 0.0
    for i in range(1, len(cold)):
        acc += (tot_a_bv[i] - tot_a_bv[i - 1]) / cold[i - 1]["BeerVolume"]
        integ_air.append(acc)
    print("\n4. SG with OG %.3f (board OG in the log %.3f, V_ref %.2f L)" % (og, board_og, args.vref))
    print("   board integral: from the logged SG %.5f mol/L, re-integrated sum(d total / BeerVolume) %.5f mol/L"
          % (c_board[-1], integ[-1]))
    series = [
        ("current model (board SG, OG %.3f)" % og, sg_of(c_board)),
        ("board totals / %.1f L, board initial D" % args.vref, sg_of([(t - tot_log[0]) / args.vref for t in tot_log])),
        ("board totals / %.1f L, initial D = 0" % args.vref,
         sg_of([(t - tot_log[0] + cold[0]["CO2MolsSol"]) / args.vref for t in tot_log])),
        ("air only (1), board volumes", sg_of(integ_air)),
        ("proposed (1)+(2): N_A / %.1f L" % args.vref, sg_of([(t - tot_a[0]) / args.vref for t in tot_a])),
        ("proposed, accounting B (air in the vented)", sg_of([(t - tot_b[0]) / args.vref for t in tot_b])),
    ]
    if v_half and v_one:
        for label, vh_mean in (("0.5 bar", v_half), ("1.0 bar", v_one)):
            v = fmt_volume - vh_mean
            series.append(("proposed, V_ref from the %s plateau (%.2f L)" % (label, v),
                           sg_of([(t - tot_a[0]) / v for t in tot_a])))
    print("   %-52s %8s %8s %8s %8s" % ("", t_end.strftime("%H:%M"), "10:22*", "11:50*", "13:24*"))
    for label, s in series:
        e = end_values(times, s, t_end, extra)
        print("   %-52s %.5f  %.5f  %.5f  %.5f" % (label, e[0], e[1], e[2], e[3]))
    print("   * extrapolated with the line of the last 3 h of each series. Hydrometer: 1.020 (sample collected 02/12 10:10);")
    print("     board with OG 1.046 at 13:24: 1.022.")
    print("   N at the end: board %.3f mol (from the first row), proposed A %.3f, B %.3f; air-only D at the start %.3f"
          % (tot_log[-1] - tot_log[0], tot_a[-1] - tot_a[0], tot_b[-1] - tot_b[0], d_air_bv[0]))

    # ----- 5. flow level error with the rebase, and the anchor of an SG reading -----
    if v_one:
        flow_level_sensitivity(times, ej_a, hs_a, [d / args.vref for d in d_air_ref], v_one, fmt_volume, og,
                               t_end, extra)
    return 0


def flow_level_sensitivity(times, ej, hs, dissolved_per_l, vh, fmt_volume, og, t_end, extra):
    """A flow level error eps scales the vented CO2 and the apparent headspace (so the headspace CO2 and the
    rebased volume V_ref = FMTVolume - Vh (1 + eps)); the dissolved CO2 is Henry per liter x V_ref. The true
    batch is taken as eps = 0. An SG reading at t_r pins the SG there: a = c_true(t_r) - N(t_r) / V_ref."""
    def per_liter(eps):
        v_ref = fmt_volume - vh * (1.0 + eps)
        tot = [(e + h) * (1.0 + eps) + d * v_ref for e, h, d in zip(ej, hs, dissolved_per_l)]
        return v_ref, [(t - tot[0]) / v_ref for t in tot]

    def sg(c):
        return xb.fermentation_state(og, c)["sg"]
    _, true_c = per_liter(0.0)
    readings = [t_end.replace(day=1, hour=18, minute=0, second=0), t_end.replace(hour=4, minute=0, second=0)]
    print("\n5. Flow level error eps with V_ref from the 1.0 bar plateau (true = eps 0), OG %.3f" % og)
    print("   SG at %s / 13:24* (extrapolated);  with an SG reading at the time shown (a = c_true - c_model there)"
          % t_end.strftime("%H:%M"))
    print("   %6s %7s %9s  %-17s %-21s %-21s" % ("eps", "V_ref", "dV (L)", "no reading",
                                                 "reading 01/12 18:00", "reading 02/12 04:00"))
    for eps in (-0.05, -0.03, 0.0, 0.03, 0.05):
        v_ref, c = per_liter(eps)
        cols = []
        for t_r in [None] + readings:
            if t_r is None:
                a = 0.0
            else:
                i = min(range(len(times)), key=lambda k: abs((times[k] - t_r).total_seconds()))
                a = true_c[i] - c[i]
            s = [sg(x + a) for x in c]
            e = end_values(times, s, t_end, extra)
            cols.append("%.5f / %.5f" % (e[0], e[-1]))
        print("   %+5.0f%% %7.2f %+9.2f  %s     %s     %s" % (100 * eps, v_ref, -vh * eps, cols[0], cols[1], cols[2]))
    c_end = true_c[-1]
    drop = og - sg(c_end)
    v0 = fmt_volume - vh
    print("   per +3%% of flow: V_ref %+.2f L, CO2 per liter %+.1f%% (1 + Vh/V = %.2f), SG drop %+.1f%% = %+.2f points"
          % (-0.03 * vh, 100 * (1.03 * v0 / (fmt_volume - 1.03 * vh) - 1),
             1 + vh / v0, 100 * ((og - sg(c_end * 1.03 * v0 / (fmt_volume - 1.03 * vh))) / drop - 1),
             1000 * ((og - sg(c_end * 1.03 * v0 / (fmt_volume - 1.03 * vh))) - drop)))


if __name__ == "__main__":
    raise SystemExit(main())
