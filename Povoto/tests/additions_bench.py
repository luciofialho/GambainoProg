"""Bench for the material additions (docs/additions.md, src/Additions.cpp).

Mirrors the firmware: dilution of the per-liter state on each addition,
equivalent original extract E = E0(OG)*D + A, the sugar pool that corrects the
CO2 yield of simple sugars (Pasteur) and the external ethanol by Tabarie's
principle with the OIML R 22 density of water-ethanol at 20 C.

The "truth" of each case is an independent balance (masses and volumes added
as given, no contraction), never the model itself.

Run: python tests/additions_bench.py
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from extract_bench import sg_to_plato, plato_to_sg, attenuation_quotient, fermentation_state  # noqa: E402

WATER = 998.2            # g/L at 20 C (the firmware's 0.9982)
ETHANOL_DENSITY = 0.78924  # g/mL at 20 C
BALLING_CO2 = 0.9565 / 2.0665  # g CO2 per g of extract fermented (Balling)
CO2_PER_EXTRACT = 2.0665 / 0.9565
# Pasteur (1860): 100 g sucrose -> 49.4 g CO2 and 51.1 g ethanol.
SUCROSE_CO2 = 0.494
GLUCOSE_CO2 = SUCROSE_CO2 / 1.0526  # 100 g sucrose = 105.26 g hexose
TYPES = {  # extract fraction y, volume per kg (L), CO2 factor
    "sucrose": (1.00, 0.62, SUCROSE_CO2 / BALLING_CO2),
    "dextrose": (0.909, 0.65, GLUCOSE_CO2 / BALLING_CO2),
    "honey": (0.80, 0.69, GLUCOSE_CO2 / BALLING_CO2),
    "dme": (0.97, 0.62, 1.0),
    "other": (None, None, 1.0),
}

# OIML R 22 (1975), density of water-ethanol at 20 C as a polynomial of the
# mass fraction p: A1 + A2 p + ... + A12 p^11 (kg/m3).
OIML_A = [998.20123, -192.9769495, 389.1238958, -1668.103923, 13522.15441,
          -88292.78388, 306287.4042, -613838.1234, 747017.2998, -547846.1354,
          223446.0334, -39032.85426]
# OIML R 22, Table I, column 20 C (mass %, kg/m3).
OIML_TABLE_20C = {0: 998.20, 1: 996.31, 2: 994.49, 3: 992.73, 4: 991.02, 5: 989.38,
                  6: 987.78, 8: 984.73, 10: 981.85, 12: 979.10, 15: 975.13,
                  20: 968.61, 30: 953.78, 50: 913.77}


def oiml_density(p):
    return sum(a * p ** i for i, a in enumerate(OIML_A))


def sg_alc(w):
    """Specific gravity 20/20 of water-ethanol with ethanol mass fraction w."""
    return oiml_density(w) / OIML_A[0]


def syrup_l_per_kg(brix):
    """Volume per kg of a solution of brix (solids 0.62 L/kg, water 1/0.9982)."""
    return brix / 100.0 * 0.62 + (1.0 - brix / 100.0) / 0.9982


def tincture_density(volume, ethanol_kg, sugars_kg):
    """Density (kg/L) of water-ethanol plus sugars, by fixed point as the firmware."""
    alcoholic = volume - sugars_kg * 0.62
    rho = 0.9982
    for _ in range(6):
        rho = sg_alc(ethanol_kg / (rho * alcoholic)) * 0.9982
    return (rho * alcoholic + sugars_kg) / volume


def extract_per_liter(p):
    """g of extract in a liter of wort of p degrees Plato."""
    return WATER * plato_to_sg(p) * p / 100.0


def plato_from_extract(e, p0):
    """Inverse of extract_per_liter by fixed point (the firmware does the same)."""
    p = p0
    for _ in range(8):
        p = 100.0 * e / (WATER * plato_to_sg(p))
    return p


class State:
    def __init__(self):
        self.c = 0.0       # mol/L of CO2 produced
        self.D = 1.0       # dilution of the original wort
        self.A = 0.0       # g/L of added extract
        self.X = 0.0       # g/L of added ethanol
        self.pool = 0.0    # g/L of added sugar still to ferment (real extract)
        self.pool_exc = 0.0  # g/L of extract-equivalent excess carried by the pool
        self.Q = 0.0       # g/L of extract-equivalent excess already realized

    def snapshot(self):
        return dict(vars(self))


def register(s, V, Va, S, eth, factor):
    f = V / (V + Va)
    s.D *= f
    s.A = s.A * f + S / (V + Va)
    s.X = s.X * f + eth / (V + Va)
    s.c *= f
    s.pool *= f
    s.pool_exc *= f
    s.Q *= f
    if S > 0 and factor != 1.0:
        s.pool += S / (V + Va)
        s.pool_exc += S * (factor - 1.0) / (V + Va)
    return f


def undo(s, V, Va, S, eth, factor):
    """Inverse of register() from the values of the entry (no snapshot)."""
    f = V / (V + Va)
    s.D /= f
    s.A = max(0.0, s.A - S / (V + Va)) / f
    s.X = max(0.0, s.X - eth / (V + Va)) / f
    s.c /= f
    if S > 0 and factor != 1.0:
        s.pool = max(0.0, s.pool - S / (V + Va))
        s.pool_exc = max(0.0, s.pool_exc - S * (factor - 1.0) / (V + Va))
    s.pool /= f
    s.pool_exc /= f
    s.Q /= f


def credit(s, dc):
    """CO2 credited to the integral (mol/L): the sugar pool ferments first."""
    s.c += dc
    if s.pool <= 0.0:
        return
    balling = 44.0095 * dc * CO2_PER_EXTRACT
    pool_balling = s.pool + s.pool_exc
    used = min(balling, pool_balling)
    frac = used / pool_balling
    s.Q += s.pool_exc * frac
    s.pool *= 1.0 - frac
    s.pool_exc *= 1.0 - frac
    if s.pool < 1e-9:
        s.pool = s.pool_exc = 0.0


def model(og, s):
    oe0 = sg_to_plato(og)
    if s.D == 1.0 and s.A == 0.0:
        oe = oe0
    else:
        oe = plato_from_extract(extract_per_liter(oe0) * s.D + s.A, oe0)
    m0 = 1000.0 * plato_to_sg(oe) * 0.9982
    me0 = m0 * oe / 100.0
    mco2 = 44.0095 * max(0.0, s.c)
    ferm = mco2 * 2.0665 / 0.9565 - s.Q
    myeast = mco2 * 0.11 / 0.9565
    eth_c = mco2 / 0.9565
    m = m0 - mco2 - myeast
    real = 100.0 * (me0 - ferm) / m
    q = attenuation_quotient(oe)
    app = (real - (1.0 - 1.0 / q) * oe) * q
    sg = plato_to_sg(app)
    if s.X > 0.0 or s.Q > 0.0:
        w_ferm = (eth_c - s.Q / 2.0665) / m
        w_total = (eth_c + s.X) / m
        sg += sg_alc(w_total) - sg_alc(w_ferm)
    abw = 100.0 * (eth_c + s.X) / m
    abv = abw * sg * 0.9982 / ETHANOL_DENSITY
    return dict(oe=oe, real=real, sg=sg, abv=abv, eth=eth_c + s.X,
                extract=me0 - ferm, m=m)


def c_for_sg(og, target, s=None):
    lo, hi = 0.0, 1.5
    for _ in range(60):
        mid = 0.5 * (lo + hi)
        st = State() if s is None else s
        st.c = mid
        if model(og, st)["sg"] > target:
            lo = mid
        else:
            hi = mid
    return 0.5 * (lo + hi)


results = []


def check(name, good, detail):
    results.append(good)
    print("%-48s %s  %s" % (name, "ok  " if good else "FAIL", detail))


def main():
    # 1. OIML formula against its own table.
    err = max(abs(oiml_density(p / 100.0) - v) for p, v in OIML_TABLE_20C.items())
    check("OIML R 22 formula vs Table I (20 C, 14 points)", err <= 0.01,
          "max error %.4f kg/m3 (SG %.6f)" % (err, err / WATER))

    # 2. No additions: identical to the current calculation.
    worst = 0.0
    for og in (1.040, 1.050, 1.060):
        for i in range(61):
            s = State()
            s.c = i * 0.01
            a, b = model(og, s), fermentation_state(og, s.c)
            worst = max(worst, abs(a["sg"] - b["sg"]), abs(a["abv"] - b["abv"]))
    check("no additions: same SG and ABV as extract_bench", worst == 0.0, "max diff %.2e" % worst)

    # 3. Water: 10% of the volume in the middle of the fermentation.
    og, V, Va = 1.050, 100.0, 10.0
    s = State()
    s.c = c_for_sg(og, 1.030)
    before = model(og, s)
    E_before = extract_per_liter(sg_to_plato(og)) * s.D + s.A
    c_before = s.c
    register(s, V, Va, 0.0, 0.0, 1.0)
    after = model(og, s)
    E_after = extract_per_liter(sg_to_plato(og)) * s.D + s.A
    drop = 1.0 - s.c / c_before, 1.0 - E_after / E_before
    rho_mix = (V * before["sg"] * WATER + Va * WATER) / (V + Va)
    check("water 10%: c and E fall 9.09%", abs(drop[0] - 1 / 11) < 1e-12 and abs(drop[1] - 1 / 11) < 1e-12,
          "c -%.4f%%, E -%.4f%%" % (100 * drop[0], 100 * drop[1]))
    d = after["sg"] - rho_mix / WATER
    check("water 10%: SG vs direct mixing", abs(d) <= 0.0002,
          "model %.5f, mix %.5f (%+.2f points)" % (after["sg"], rho_mix / WATER, 1000 * d))
    d = after["abv"] - before["abv"] * V / (V + Va)
    check("water 10%: ABV diluted", abs(d) <= 0.02,
          "model %.3f%%, mix %.3f%% (%+.3f)" % (after["abv"], before["abv"] * V / (V + Va), d))

    # 4. Sugar: 1 kg sucrose in 100 L, fermentation stopped at 1.010.
    og, V, kg = 1.050, 100.0, 1.0
    y, vol, factor = TYPES["sucrose"]
    Va, S = kg * vol, kg * 1000.0 * y
    for corrected in (True, False):
        s = State()
        s.c = c_for_sg(og, 1.010)
        stop = model(og, s)
        register(s, V, Va, S, 0.0, factor if corrected else 1.0)
        armed = model(og, s)
        # Refermentation with Pasteur's yield, credited in small steps.
        total = SUCROSE_CO2 * S / 44.0095 / (V + Va)
        for _ in range(200):
            credit(s, total / 200)
        end = model(og, s)
        f = V / (V + Va)
        # Truth: all the sucrose leaves the extract (Pasteur's glycerol and
        # succinic acid, ~3.9% of it, stay: shown, not corrected), ethanol 51.1%.
        true_extract = stop["extract"] * f
        true_eth = stop["eth"] * f + 0.511 * S / (V + Va)
        tag = "with pool" if corrected else "without pool"
        if corrected:
            check("sugar: OE_eq rises ~0.83 P", 0.80 <= armed["oe"] - stop["oe"] <= 0.86,
                  "%.3f -> %.3f P (+%.3f)" % (stop["oe"], armed["oe"], armed["oe"] - stop["oe"]))
        de = end["extract"] - true_extract
        check("sugar %s: extract vs balance" % tag, abs(de) <= 0.15 or not corrected,
              "model %.2f, balance %.2f g/L (%+.2f; glycerol+succinic would add %.2f)"
              % (end["extract"], true_extract, de, 0.039 * S / (V + Va)))
        dm = end["eth"] / true_eth - 1.0
        check("sugar %s: ethanol vs balance" % tag, abs(dm) <= 0.02,
              "model %.2f, balance %.2f g/L (%+.2f%%)" % (end["eth"], true_eth, 100 * dm))
        print("    SG %.4f -> %.4f -> %.4f; ABV %.2f%% -> %.2f%% (+%.2f)"
              % (stop["sg"], armed["sg"], end["sg"], stop["abv"], end["abv"], end["abv"] - stop["abv"]))

    # 5. Vodka: 1 L at 40% in 20 L of beer at ~5% and ~1.010.
    og, V, Va, abv_add = 1.048, 20.0, 1.0, 40.0
    s = State()
    s.c = c_for_sg(og, 1.010)
    beer = model(og, s)
    eth = Va * 1000.0 * abv_add / 100.0 * ETHANOL_DENSITY
    # Vodka density from OIML: mass fraction from the ethanol mass and its density.
    rho_v = WATER
    for _ in range(20):
        rho_v = oiml_density(eth / (Va * rho_v))
    register(s, V, Va, 0.0, eth, 1.0)
    mix = model(og, s)
    true_abv = (beer["abv"] * V + abv_add * Va) / (V + Va)
    true_sg = (V * beer["sg"] * WATER + Va * rho_v) / (V + Va) / WATER
    check("vodka: ABV", abs(mix["abv"] - true_abv) <= 0.05,
          "beer %.2f%% -> model %.3f%%, balance %.3f%%" % (beer["abv"], mix["abv"], true_abv))
    check("vodka: SG", abs(mix["sg"] - true_sg) <= 0.0003,
          "beer %.4f -> model %.5f, mixing %.5f (%+.2f points; drop %.2f points)"
          % (beer["sg"], mix["sg"], true_sg, 1000 * (mix["sg"] - true_sg), 1000 * (beer["sg"] - mix["sg"])))

    # 6. OG corrected after an addition: E follows E0(OG)*D + A.
    s = State()
    register(s, 100.0, 5.0, 2000.0, 0.0, 1.0)
    for og in (1.045, 1.055):
        e = extract_per_liter(model(og, s)["oe"])
        e_ref = extract_per_liter(sg_to_plato(og)) * s.D + s.A
        check("OG %.3f after an addition: E = E0*D + A" % og, abs(e - e_ref) < 1e-6,
              "%.4f vs %.4f g/L" % (e, e_ref))

    # 7. Undo right after an addition restores the state.
    s = State()
    s.c = 0.3
    register(s, 100.0, 10.0, 0.0, 500.0, 1.0)  # an earlier addition
    ref = s.snapshot()
    args = (110.0, 0.62, 1000.0, 0.0, TYPES["sucrose"][2])
    register(s, *args)
    undo(s, *args)
    diff = max(abs(getattr(s, k) - v) for k, v in ref.items())
    check("undo right after the addition", diff < 1e-12, "max diff %.1e" % diff)

    # 8. Quantities of the materials (Additions.cpp, buildPlan).
    # Lactose monohydrate: apparent molar volume at 25 C, 0.03-0.10 mol/kg
    # (Sargent et al. 2004, ThermoML 10.1016/j.jct.2004.03.018): 224.7-226.4 cm3/mol.
    lactose = (224.7 + 225.8 + 226.4) / 3 / 360.31
    check("lactose: 0.63 L/kg from Sargent 2004", abs(lactose - 0.63) < 0.005, "%.4f L/kg" % lactose)
    honey = syrup_l_per_kg(82.0)
    check("honey: 82% sugars gives the 0.69 L/kg of the table", abs(honey - 0.69) < 0.005,
          "%.4f L/kg" % honey)
    fruit = 1.0 / syrup_l_per_kg(10.0)
    wort = plato_to_sg(10.0) * 0.9982
    check("10 Brix: syrup density near the wort density", abs(fruit / wort - 1) < 0.005,
          "%.4f vs %.4f kg/L" % (fruit, wort))
    rho = tincture_density(1.0, 0.40 * 789.24 / 1000.0, 0.0)
    abv_back = 100.0 * 0.40 * 789.24 / 1000.0 / 0.78924
    w = 0.40 * 0.78924 / rho
    check("tincture 40% ABV: density consistent with OIML", abs(sg_alc(w) * 0.9982 - rho) < 1e-6,
          "%.5f kg/L (w %.4f, ABV %.1f)" % (rho, w, abv_back))
    sweet = tincture_density(1.0, 0.40 * 0.78924, 0.200)
    check("tincture with 0.2 kg of sugars is denser", sweet > rho + 0.05, "%.4f vs %.4f kg/L" % (sweet, rho))
    for mass, volume, ok in ((1.000, 1.000, True), (10.0, 1.0, False), (1.08, 1.0, True)):
        ratio = mass / volume / 0.9982
        check("water %.3f kg in %.3f L: %s" % (mass, volume, "accepted" if ok else "refused"),
              (abs(ratio - 1) <= 0.15) == ok, "ratio %.3f" % ratio)

    print("\nRESULT: %s" % ("PASS" if all(results) else "FAIL"))
    return 0 if all(results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
