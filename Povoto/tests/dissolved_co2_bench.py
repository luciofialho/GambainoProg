"""Bench test of the dissolved-CO2 states (docs/dissolved-co2.md).

Mirrors PressureControl.cpp: the four states, the gas-phase rate over the gCO2
window, the hybrid half-life with its deadband, the hop-task rule and the armed
half-life. The fermenter is simulated: CO2 generation, transfer between liquid
and headspace with a time constant, reliefs at a threshold, temperature steps.
The "measured" gas phase is ejected + headspace, as in the firmware.
Run: python tests/dissolved_co2_bench.py
"""
import math
import random
import statistics
import nucleation_estimate as ne
import vent_model as vm

R = 0.0831446      # L.bar/(mol.K)
PATM = 0.93
ABV = 4.0          # % v/v, fixed: the bench has no fermentation model for the ABV
M = 44.01
DT = 60            # s, one step = one CO2 sample
# Firmware constants
EXIT, RETURN, RETURN_ARMED = 0.3, 0.5, 0.3
EXIT_HOLD, RETURN_HOLD, ARMED_HOLD = 180 * 60, 360 * 60, 60 * 60
ARMED_MAX_AGE = 7 * 86400
MIN_SAMPLES, HIST = 60, 71
TASK_QUIET = 80 * 60
STEP_GPLD = 50.0
DEADBAND = 0.05
BOOT_WAIT = 120
HENRY_WIN = 30     # samples (60 s): 30-min mean of Henry


def henry(p, t, v, abv=ABV):
    # Partial pressure of CO2: P_abs * (1 - y), as CO2DissolvedMols() in the firmware.
    tk = t + 273.15
    kh = 0.0334 * math.exp(2400 * (1 / tk - 1 / 298.15))
    p_abs = p + PATM
    return kh * p_abs * (1 - vm.vent_vapor_fraction(t, abv, p_abs)) * 0.986923 * v


class Fermenter:
    """Physical side. Pressures in bar gauge, headspace CO2 above the start."""

    def __init__(self, beer=100.0, headspace=30.0, temp=20.0, threshold=1.0, f=0.938, tau_h=2.0):
        # tau_h: liquid-gas transfer time constant (batch 160, 30/09: ~2 h)
        self.v, self.vh, self.t, self.thr, self.f = beer, headspace, temp, threshold, f
        self.tau = tau_h * 3600
        self.n = threshold * 0.97 * headspace / (R * (temp + 273.15))  # gas moles
        self.dissolved = henry(self.p, temp, beer)
        self.ejected = 0.0
        self.reliefs = 0
        self.gen_gpld = 0.0      # generation, g/L/d
        self.extra_release = 0.0  # mol/s forced out of the liquid (nucleation)
        # Measurement error of the headspace CO2: the firmware uses the beer
        # temperature, the gas follows the cooling cycles; plus sensor noise.
        self.gas_temp_offset = 0.0
        self.noise_bar = 0.0
        self.hs_applied = None   # headspace the firmware uses (None = the real one)

    def app_hs(self):
        return self.vh if self.hs_applied is None else self.hs_applied

    def app_v(self):
        return self.v + self.vh - self.app_hs()

    def add_liquid(self, liters):
        # CO2-free liquid pushed in with the fermenter closed: the gas (absolute
        # moles) is compressed; the firmware keeps the old headspace.
        if self.hs_applied is None:
            self.hs_applied = self.vh
        n_abs = (self.p + PATM) * self.vh / (R * (self.t + 273.15))
        self.vh -= liters
        self.v += liters
        self.p = n_abs * R * (self.t + 273.15) / self.vh - PATM

    @property
    def p(self):
        return self.n * R * (self.t + 273.15) / self.vh

    @p.setter
    def p(self, value):
        self.n = value * self.vh / (R * (self.t + 273.15))

    def gas_mols(self):
        return self.n

    def step(self, relief_enabled=True):
        # The CO2 is produced in the beer and leaves it by transfer to the gas.
        self.dissolved += self.gen_gpld * self.v / M / 86400 * DT
        eq = henry(self.p, self.t, self.v)
        transfer = (self.dissolved - eq) * (1 - math.exp(-DT / self.tau))
        forced = min(self.extra_release * DT, self.dissolved - transfer)
        self.dissolved -= transfer + forced
        self.n += transfer + forced
        if relief_enabled and self.p > self.thr:
            n_after = self.n * self.f
            self.ejected += self.n - n_after
            self.n = n_after
            self.reliefs += 1

    def measured_gas(self):
        tk = self.t + 273.15
        p_gas = self.n * R * (tk + self.gas_temp_offset) / self.vh + random.gauss(0.0, self.noise_bar)
        return self.ejected + p_gas * self.app_hs() / (R * tk)

    def true_total(self):
        return self.ejected + self.gas_mols() + self.dissolved


class Firmware:
    """Logic of PressureControl.cpp (dissolved-CO2 part)."""

    def __init__(self, fer, state=1):
        self.fer = fer
        self.state = state          # 0 half-life, 1 equilibrium, 2 initial, 3 armed
        self.d = fer.dissolved
        self.hs = []                # (now, Henry), last HENRY_WIN samples
        self.gas_hist = []          # (now, gas): displayed gCO2/L/d = gas leaving the beer
        self.display = math.nan
        self.base = None
        self.hist = []
        self.since = None
        self.hold = 0
        self.rate = math.nan
        self.last_relief = fer.reliefs
        self.now = 10**6            # s since boot
        self.task = 0
        self.last_task = None
        self.task_rule_before = False   # Gas kept D (before section 16)
        self.armed_at = 0
        self.epoch = 1_800_000_000
        self.events = []

    def set_state(self, nxt, why):
        if nxt == self.state:
            return
        self.events.append((self.now, self.state, nxt, why))
        self.state = nxt
        self.armed_at = self.epoch if nxt == 3 else 0
        self.since, self.hold, self.base = None, 0, None

    def reboot(self):
        self.now, self.base, self.hist, self.since, self.hold = 0, None, [], None, 0
        self.hs, self.gas_hist = [], []

    def fermentables_added(self):
        if self.state == 0:
            self.set_state(3, 'fermentables added')
        elif self.state == 3:
            self.armed_at = self.epoch

    def total(self):
        return self.fer.measured_gas() + self.d

    def update_dissolved(self):
        fer = self.fer
        if self.state in (1, 2):
            self.d = sum(h for _, h in self.hs) / len(self.hs) if self.hs else henry(fer.p, fer.t, fer.v)
            self.base = None
            return
        if self.now < BOOT_WAIT:
            self.base = None
            return
        gas = fer.measured_gas()
        h = henry(fer.p, fer.t, fer.app_v())
        hop = self.task in (3, 4, 5)         # Addition, dry and dynamic hopping
        # Dump keeps D; Gas follows the half-life (its window is not counted).
        other = self.task == 1 or (self.task == 2 and self.task_rule_before)
        if self.base is not None and not other:
            dg = gas - self.base
            if abs(dg) < DEADBAND:
                return
            if dg > 0:
                rel = self.d if hop else max(0.0, self.d - h)
                self.d -= min(dg, rel)
            elif dg < 0:
                self.d += min(-dg, max(0.0, h - self.d))
            self.d = max(0.0, self.d)
        self.base = gas

    def register_addition(self, liters):
        # shiftHeadspaceForAddition: the headspace CO2 jump goes to D (half-life).
        fer = self.fer
        before = fer.measured_gas()
        fer.hs_applied = fer.app_hs() - liters
        jump = fer.measured_gas() - before
        if self.state in (0, 3):
            self.d = max(0.0, self.d - jump)
            if self.base is not None:
                self.base += jump
        else:
            self.base = None

    def events_check(self):
        if self.state == 2 and self.fer.reliefs >= 3:
            self.set_state(1, 'reliefs started')
        if self.state == 3 and self.epoch - self.armed_at > ARMED_MAX_AGE:
            self.set_state(0, 'armed expired')

    def rate_sample(self, gas):
        fer = self.fer
        self.gas_hist.append((self.now, gas))
        self.gas_hist = self.gas_hist[-HIST:]
        h = self.gas_hist
        n = len(h)
        if n >= 5:
            k = 1 if n < 9 else min(n // 3, 10)
            a = sum(v for _, v in h[:k]) / k
            b = sum(v for _, v in h[-k:]) / k
            ta = sum(t for t, _ in h[:k]) / k
            tb = sum(t for t, _ in h[-k:]) / k
            self.display = (b - a) * M * 86400 / (fer.v * (tb - ta))
        self.hs.append((self.now, henry(fer.p, fer.t, fer.app_v())))
        self.hs = self.hs[-HENRY_WIN:]

    def sample(self):
        fer = self.fer
        if self.now < BOOT_WAIT:
            return
        gas = fer.measured_gas()
        self.rate_sample(gas)
        ext = False
        if self.hist and fer.reliefs == self.last_relief:
            ext = (gas - self.hist[-1][1]) * M * 86400 / (fer.v * DT) > STEP_GPLD
        self.last_relief = fer.reliefs
        self.hist.append((self.now, gas, ext))
        self.hist = self.hist[-HIST:]
        quiet = self.last_task is None or self.now - self.last_task >= TASK_QUIET
        rate = math.nan
        if len(self.hist) >= MIN_SAMPLES and self.task == 0 and quiet and not any(h[2] for h in self.hist):
            k = min(len(self.hist) // 3, 10)
            a = sum(h[1] for h in self.hist[:k]) / k
            b = sum(h[1] for h in self.hist[-k:]) / k
            ta = sum(h[0] for h in self.hist[:k]) / k
            tb = sum(h[0] for h in self.hist[-k:]) / k
            rate = (b - a) * M * 86400 / (fer.v * (tb - ta))
        self.rate = rate
        armed = self.state == 3
        ret = RETURN_ARMED if armed else RETURN
        nxt, hold = self.state, 0
        if math.isfinite(rate):
            if self.state == 1 and rate < EXIT:
                nxt, hold = 0, EXIT_HOLD
            elif self.state in (0, 3) and rate > ret:
                nxt, hold = 1, ARMED_HOLD if armed else RETURN_HOLD
        if nxt == self.state:
            self.since = None
            return
        self.since = self.since if self.since is not None else self.now
        if self.now - self.since >= hold:
            self.set_state(nxt, 'rate')

    def tick(self):
        self.now += DT
        self.epoch += DT
        self.events_check()
        self.update_dissolved()
        self.sample()


def run(fw, seconds, relief=True, each=None):
    for _ in range(int(seconds // DT)):
        fw.fer.step(relief and fw.task == 0)
        fw.tick()
        if each:
            each(fw)


def pts(mols, v):
    return mols * 0.444 * 100 / v


results = []


def check(name, cond, detail):
    results.append((name, bool(cond)))
    print(f"{'PASS' if cond else 'FAIL'}  {name}: {detail}")


# 1. Active fermentation stays in equilibrium; the end of it goes to half-life.
fer = Fermenter()
fw = Firmware(fer, state=1)
fer.gen_gpld = 8.0
run(fw, 2 * 86400)
check("active stays equilibrium", fw.state == 1 and not fw.events,
      f"rate {fw.rate:.2f} g/L/d, events {fw.events}")
fer.gen_gpld = 0.1
# The beer keeps releasing its supersaturation for some hours (tau ~2 h), then
# the 3-h exit hold runs.
t_stop = fw.now
end_total = []
run(fw, 16 * 3600, each=lambda f: end_total.append(f.fer.measured_gas() + f.d))
exit_ev = [e for e in fw.events if e[2] == 0]
check("end of fermentation -> half-life", fw.state == 0 and exit_ev,
      f"after {(exit_ev[0][0] - t_stop) / 3600 if exit_ev else math.nan:.1f} h; counted in 16 h "
      f"{end_total[-1] - end_total[0]:+.3f} mol (generation {0.1 * fer.v / M * 16 / 24:.3f})")

# 2. Cold crash in half-life: absorption is not production (true production 0).
fer = Fermenter(temp=20.0)
fer.gen_gpld = 0.0
fw = Firmware(fer, state=0)
fw.d = fer.dissolved
run(fw, 3600)
t0, s0 = fw.total(), fer.true_total()
for temp in (15, 10, 5, 2):
    fer.t = temp
    run(fw, 12 * 3600)
err = (fw.total() - t0) - (fer.true_total() - s0)
check("cold crash conserved", abs(pts(err, fer.v)) < 0.05 and fw.state == 0,
      f"counted {fw.total() - t0:+.3f} mol, true {fer.true_total() - s0:+.3f} mol ({pts(err, fer.v):+.3f} pt), state {fw.state}")

# 3. Oscillating gas phase (cooling cycles) without generation: no ratchet.
random.seed(1)
fer = Fermenter(temp=5.0)
fer.noise_bar = 0.003
fw = Firmware(fer, state=0)
fw.d = fer.dissolved - 1.0                 # undersaturated after a cold crash
run(fw, 3600)
t0 = fw.total()
k = 0


def oscillate(f):
    global k
    k += 1
    f.fer.gas_temp_offset = 2.0 * math.sin(2 * math.pi * k * DT / 5400)  # 90-min cooling cycle


run(fw, 3 * 86400, each=oscillate)
check("oscillation does not ratchet", abs(pts(fw.total() - t0, fer.v)) < 0.1,
      f"counted {fw.total() - t0:+.3f} mol ({pts(fw.total() - t0, fer.v):+.3f} pt) in 3 days")

# 4. Hop creep 0.2 g/L/d in half-life: counted (slowly), state stays half-life.
fer = Fermenter(temp=20.0)
fw = Firmware(fer, state=0)
fw.d = fer.dissolved
run(fw, 3600)
t0, s0 = fw.total(), fer.true_total()
fer.gen_gpld = 0.2
run(fw, 5 * 86400)
counted, true = fw.total() - t0, fer.true_total() - s0
check("hop creep counted, stays half-life", fw.state == 0 and counted > 0.7 * true,
      f"counted {counted:+.3f} mol of {true:+.3f} true ({counted / true:.0%}), state {fw.state}")

# 5. Dry hopping nucleation inside the task window: not production.
fer = Fermenter(temp=20.0)
fw = Firmware(fer, state=0)
fw.d = fer.dissolved
run(fw, 3600)
t0, s0 = fw.total(), fer.true_total()
fw.task = 4
fer.extra_release = 0.27 / (20 * 60)      # 0.27 mol in 20 min (batch 159)
run(fw, 20 * 60, relief=False)
fer.extra_release = 0.0
run(fw, 20 * 60, relief=False)            # rest of the 10 + 30 min window
fw.task, fw.last_task = 0, fw.now
run(fw, 2 * 86400)                        # reabsorption and reliefs
err = (fw.total() - t0) - (fer.true_total() - s0)
check("nucleation in window not production", abs(pts(err, fer.v)) < 0.05 and fw.state == 0,
      f"counted {fw.total() - t0:+.3f} mol, true {fer.true_total() - s0:+.3f} ({pts(err, fer.v):+.3f} pt)")

# 6. Nucleation longer than the window: the tail becomes production, then debt.
fer = Fermenter(temp=20.0)
fw = Firmware(fer, state=0)
fw.d = fer.dissolved
run(fw, 3600)
t0, s0 = fw.total(), fer.true_total()
fw.task = 4
fer.extra_release = 0.27 / (90 * 60)      # 0.27 mol in 90 min, window 40 min
run(fw, 40 * 60, relief=False)
fw.task, fw.last_task = 0, fw.now
run(fw, 50 * 60)
fer.extra_release = 0.0
peak = fw.total() - t0
run(fw, 2 * 86400)
check("long nucleation: bounded, transient", pts(peak, fer.v) < 0.1 and fw.state == 0,
      f"counted at the end of nucleation {peak:+.3f} mol ({pts(peak, fer.v):+.3f} pt), after 2 days {fw.total() - t0:+.3f}")

# 6b. Addition task in half-life: 4.78 L of CO2-free liquid (5 kg of fruit
# puree) pushed in with the fermenter closed (min 2-8), 0.27 mol of nucleation
# in 20 min, task 10 min + window 30 min, registered at min 15. The window
# takes the gas that appears from the liquid (the compression included); the
# registration gives the compression back. "Before": the Addition kept D.
# The error is in the produced-CO2 integral (updateCO2MolsProducedPerLiter):
# a rise of the total is credited, a fall becomes debt that only later
# production pays. No production here: the credited CO2 must stay ~0.
def addition_run(liters, nucleation, before=False, register_min=15):
    fer = Fermenter(temp=20.0)
    fw = Firmware(fer, state=0)
    fw.d = fer.dissolved
    run(fw, 3600)
    acc = {"last": fw.total(), "credited": 0.0, "debt": 0.0}

    def integral(f):
        delta = f.total() - acc["last"]
        acc["last"] = f.total()
        if delta < 0:
            acc["debt"] -= delta
        else:
            pay = min(delta, acc["debt"])
            acc["debt"] -= pay
            acc["credited"] += delta - pay

    if before:
        fw.task = 1                          # the old rule: D kept, baseline moves
    else:
        fw.task = 3
    for minute in range(40):
        if 2 <= minute < 8:
            fer.add_liquid(liters / 6)
        fer.extra_release = nucleation / 20 / 60 if 2 <= minute < 22 else 0.0
        if minute == register_min:
            if before:
                fer.hs_applied -= liters
                fw.base = None
            else:
                fw.register_addition(liters)
        run(fw, 60, relief=False, each=integral)
    fw.task, fw.last_task = 0, fw.now
    run(fw, 2 * 86400, each=integral)
    return acc["credited"], acc["debt"], fer.v


old, old_debt, v_add = addition_run(4.78, 0.27, before=True)
new, new_debt, _ = addition_run(4.78, 0.27)
old_water, _, v_water = addition_run(10.0, 0.0, before=True)
new_water, water_debt, _ = addition_run(10.0, 0.0)
check("addition: nucleation and compression not production",
      abs(pts(new, v_add)) < 0.03 and abs(pts(new_water, v_water)) < 0.03,
      f"credited after 2 days, 4.78 L + 0.27 mol: {new:+.3f} mol ({pts(new, v_add):+.3f} pt), debt {new_debt:.3f} "
      f"(before {old:+.3f} mol, {pts(old, v_add):+.3f} pt, debt {old_debt:.3f}); 10 L of water {new_water:+.3f} mol, "
      f"debt {water_debt:.3f} (before {old_water:+.3f}, {pts(old_water, v_water):+.3f} pt)")

# 7. Refermentation without addition: back to equilibrium after ~7 h.
fer = Fermenter(temp=20.0)
fw = Firmware(fer, state=0)
fw.d = fer.dissolved
run(fw, 3 * 3600)
start = fw.now
fer.gen_gpld = 1.5
run(fw, 12 * 3600)
ev = [e for e in fw.events if e[2] == 1]
check("refermentation returns (not armed)", fw.state == 1 and ev,
      f"after {(ev[0][0] - start) / 3600 if ev else math.nan:.1f} h")

# 8. Armed by added fermentables: back to equilibrium after ~2-3 h at 0.5 g/L/d.
fer = Fermenter(temp=20.0)
fw = Firmware(fer, state=0)
fw.d = fer.dissolved
run(fw, 3 * 3600)
fw.fermentables_added()
start = fw.now
fer.gen_gpld = 0.5
run(fw, 12 * 3600)
ev = [e for e in fw.events if e[2] == 1]
check("armed returns sooner", fw.state == 1 and ev and ev[0][1] == 3,
      f"after {(ev[0][0] - start) / 3600 if ev else math.nan:.1f} h")

# 9. Armed without refermentation expires after 7 days.
fer = Fermenter(temp=20.0)
fw = Firmware(fer, state=0)
fw.d = fer.dissolved
fw.fermentables_added()
run(fw, 7 * 86400 + 3600)
check("armed expires", fw.state == 0 and fw.events[-1][3] == 'armed expired', f"events {[e[3] for e in fw.events]}")

# 10. Reboot in half-life keeps the state and the dissolved amount.
fer = Fermenter(temp=20.0)
fw = Firmware(fer, state=0)
fw.d = fer.dissolved - 0.3
run(fw, 3600)
d0 = fw.d
fw.reboot()
run(fw, 3 * 3600)
check("reboot keeps half-life", fw.state == 0 and abs(fw.d - d0) < 0.05, f"D {d0:.3f} -> {fw.d:.3f} mol")

# 11. Gas added outside a task: no rate decision while it is in the window.
fer = Fermenter(temp=20.0)
fw = Firmware(fer, state=0)
fw.d = fer.dissolved
run(fw, 3 * 3600)
fer.thr = 3.0                              # no relief after the injection
fer.p += 0.3                               # CO2 injected
decisions = []
run(fw, 60 * 60, each=lambda f: decisions.append(f.rate))
check("external step: no decision", all(not math.isfinite(r) for r in decisions[1:]) and fw.state == 0,
      f"finite rates in the next hour: {sum(math.isfinite(r) for r in decisions[1:])}")

# ---- gCO2/L/d = gas leaving the beer; dissolved = 30-min mean of Henry
# (docs/gco2-rate.md, docs/dissolved-co2.md). The simulated beer produces the
# CO2 and transfers it to the gas with a 2-h time constant.
def active_fermenter():
    fer = Fermenter(temp=20.0, threshold=0.826, tau_h=2.0)
    fer.gen_gpld = 8.6
    fw = Firmware(fer, state=1)
    run(fw, 12 * 3600)
    return fer, fw


fer, fw = active_fermenter()
steady = []
run(fw, 3 * 3600, each=lambda f: steady.append(f.display))
check("steady relief cycle: gCO2 = production",
      abs(statistics.mean(steady) - 8.6) < 0.3 and statistics.pstdev(steady) < 0.3,
      f"mean {statistics.mean(steady):.2f}, sd {statistics.pstdev(steady):.2f} g/L/d (production 8.6)")

# Set point rise: the gas leaving the beer dips (the beer absorbs), no spike.
fer.thr = 1.548
seen = []
run(fw, 4 * 3600, each=lambda f: seen.append(f.display))
check("set point rise: no spike, gas leaving below production",
      max(seen) < 8.6 * 1.1 and min(seen) > 0.0,
      f"{min(seen):.2f}..{max(seen):.2f} g/L/d while rising (production 8.6)")

# After the transition the SG error undoes itself: counted total vs true.
fer, fw = active_fermenter()
bias0 = (fer.measured_gas() + fw.d) - fer.true_total()
fer.thr = 1.548
run(fw, 3 * 3600)
bias_rise = (fer.measured_gas() + fw.d) - fer.true_total()
run(fw, 10 * 3600)
bias_end = (fer.measured_gas() + fw.d) - fer.true_total()
check("SG error of a pressure rise undoes itself",
      abs(bias_end - bias0) < 0.2 * max(abs(bias_rise - bias0), 0.1),
      f"counted - true: {bias0:+.3f} before, {bias_rise:+.3f} during, {bias_end:+.3f} 10 h after "
      f"({pts(bias_rise - bias0, fer.v):+.2f} pt at most)")

# Cooling ramp 2 C/h, 20 -> 15 C: the beer absorbs, the gas leaving dips.
fer, fw = active_fermenter()
seen = []


def cooling(f):
    f.fer.t = max(15.0, f.fer.t - 2.0 / 60.0)
    seen.append(f.display)


run(fw, 5 * 3600, each=cooling)
check("cooling ramp: no spike", max(seen) < 8.6 * 1.1,
      f"{min(seen):.2f}..{max(seen):.2f} g/L/d while cooling (production 8.6)")

# Reboot without the buffers: the window refills from zero.
fer, fw = active_fermenter()
fw.reboot()
seen = []
run(fw, 3 * 3600, each=lambda f: seen.append(f.display))
after = [v for v in seen[75:] if math.isfinite(v)]
check("reboot keeps the rate", after and max(abs(v - 8.6) for v in after) < 0.5,
      f"after the window refills: {min(after):.2f}..{max(after):.2f} g/L/d")


# Quick reboot with the buffers restored (PressureControl.cpp, restoreCO2Buffers):
# the saved gas samples are shifted in time by the gap and stitched to the
# current gas phase at their last rate (10 samples). The reboot also loses
# 0.26 mol of ejected CO2 not yet saved in the counters.
def stitch_restore(fw, gap_s, lost_ejected):
    fer = fw.fer
    saved_gas = list(fw.gas_hist)
    saved_hs = list(fw.hs)
    for _ in range(int(gap_s // DT)):          # the beer goes on during the boot
        fer.step(True)
    fer.ejected -= lost_ejected                # ejected since the last counters save
    t_off = fw.now + gap_s
    fw.reboot()
    fw.now = BOOT_WAIT
    tail = saved_gas[-10:]
    n = len(tail)
    sx = sum(t for t, _ in tail); sy = sum(v for _, v in tail)
    slope = (n * sum(t * v for t, v in tail) - sx * sy) / (n * sum(t * t for t, _ in tail) - sx * sx)
    last_t = saved_gas[-1][0] - t_off + fw.now
    shift = fer.measured_gas() - (saved_gas[-1][1] + slope * (fw.now - last_t))
    fw.gas_hist = [(t - t_off + fw.now, v + shift) for t, v in saved_gas]
    fw.hs = [(t - t_off + fw.now, h) for t, h in saved_hs]


fer, fw = active_fermenter()
before = []
run(fw, 3600, each=lambda f: before.append(f.display))
stitch_restore(fw, 60, 0.26)
after = []
run(fw, 2 * 3600, each=lambda f: after.append(f.display))
check("quick reboot, buffers restored: display continues",
      max(abs(v - 8.6) for v in after if math.isfinite(v)) < 0.6,
      f"before {min(before):.2f}..{max(before):.2f}, after {min(after):.2f}..{max(after):.2f} g/L/d "
      f"(0.26 mol of ejected lost)")

# 15. Nucleation window estimate (docs/dissolved-co2.md, section 8): information
# only. Gas-phase CO2 (ejected + headspace), a line over the CO2 buffer (71
# samples of 60 s) as the reference, and 3 h of observation in 10-min blocks.
def nuc_run(extra_mol, nuc_min, noise_bar, configured=30.0, bg0=6.0, bg_slope=-0.1, task_min=5,
            disturb_at_min=None, vent_in_task=False, reboot_min_before=None, step_in_reference=False,
            seed=7, step_gpld=0.0, ramp_gpld_per_h=0.0, task_min_before=None, tau_h=2.0):
    random.seed(seed)
    fer = Fermenter(temp=20.0, tau_h=tau_h)
    fer.noise_bar = noise_bar
    fer.gen_gpld = bg0
    fw = Firmware(fer, state=1)
    est = ne.Estimator()
    hours = [0.0]
    stepped = [False]
    stepped_h = [0.0]
    out = {}

    def feed(f):
        hours[0] += DT / 3600
        if stepped[0]:
            stepped_h[0] += DT / 3600
        f.fer.gen_gpld = bg0 + bg_slope * hours[0] + (step_gpld + ramp_gpld_per_h * stepped_h[0] if stepped[0] else 0.0)
        if f.hist:
            _, gas, ext = f.hist[-1]
            est.sample(int(f.now * 1000), gas, f.fer.p, ext)
        r = est.take_result()
        if r:
            out["res"] = r

    def reference():
        now_ms = int(fw.now * 1000)
        last_task = now_ms - task_min_before * 60000 if task_min_before is not None else None
        return ne.fit_reference([(int(t * 1000), g, e) for t, g, e in fw.hist], now_ms, last_task)
    run(fw, 24 * 3600, each=feed)       # the beer settles at its slowly falling production
    if step_in_reference:
        run(fw, 30 * 60, each=feed)
        fer.n += 4.0                    # gas added outside a relief: externalStep in the buffer
        run(fw, 60, relief=False, each=feed)
        run(fw, 19 * 60, each=feed)
    elif reboot_min_before is not None:
        run(fw, 60 * 60, each=feed)
        fw.reboot()                     # the buffer restarts (a reboot without the saved buffers)
        run(fw, reboot_min_before * 60, each=feed)
    else:
        run(fw, 60 * 60, each=feed)
    ref = reference()
    out["ref"] = ref
    g_start = fer.measured_gas() if noise_bar == 0 else None
    est.task_started(int(fw.now * 1000), fer.measured_gas(), ref, fer.p)
    stepped[0] = True
    fer.extra_release = extra_mol / (nuc_min * 60) if extra_mol else 0.0
    if vent_in_task:
        fer.n *= 0.01                   # opened to the atmosphere for the addition
    run(fw, task_min * 60, each=feed)
    g0 = fer.measured_gas() if noise_bar == 0 else None
    out['g_start'] = g_start
    est.task_ended(int(fw.now * 1000), fer.measured_gas(), configured, fer.p)
    elapsed = task_min
    while elapsed < 190 and "res" not in out:
        if elapsed >= nuc_min:
            fer.extra_release = 0.0
        if disturb_at_min is not None and abs(elapsed - disturb_at_min) < 0.5:
            est.disturb("setpoint change", int(fw.now * 1000))
        run(fw, 60, each=feed)
        elapsed += 1
        if noise_bar == 0 and elapsed == task_min + 30:
            out['g30'] = fer.measured_gas()
    out["g_obs"] = fer.measured_gas() - g0 if g0 is not None else None
    return out


t0run = nuc_run(0.0, 90, 0.0)
t1run = nuc_run(0.27, 90, 0.0)
truth_early = (t1run['g30'] - t1run['g_start']) - (t0run['g30'] - t0run['g_start'])  # task + first 30 min
r = nuc_run(0.27, 90, 0.001)["res"]
early = r["during_task"] + r["inside"]
check("nucleation estimate: window and mols (0.27 mol in 90 min, trending background)",
      r["quality"] == ne.OK and 70 <= r["estimated_min"] <= 100 and abs(early - truth_early) < 0.02
      and r["inside"] > 0.05 and r["during_task"] > 0.0,
      f"window {r['estimated_min']:.0f} min (10-min blocks; configured 30), excess {r['during_task']:.3f} during the task "
      f"+ {r['inside']:.3f} inside = {early:.3f} mol (true {truth_early:.3f}); after the window {r['after']:+.3f} mol "
      f"(the line of a 70-min reference drifts from the real background over 3 h), "
      f"sigma_block {r['block_sigma']:.4f} mol, largest block {r['peak_block']:.3f} mol, {r['quality']}")

r = nuc_run(0.27, 90, 0.012)["res"]
check("nucleation estimate: noisy baseline", r["quality"] == ne.NOISY_BASELINE and math.isnan(r["estimated_min"]),
      f"sigma_block {r['block_sigma']:.3f} mol, largest block {r['peak_block']:.3f} mol (needs 4 sigma), {r['quality']}")

def gpld(slope_mol_s, v=100.0):
    return slope_mol_s * 86400.0 * 44.01 / v

r = nuc_run(0.27, 90, 0.001)["res"]
check("nucleation estimate: settles on the reference without hop creep",
      r["quality"] == ne.OK and r["settled_on"] == ne.SETTLED_REFERENCE,
      f"window {r['estimated_min']:.0f} min, {r['settled_on']}, rate after {gpld(r['post_slope']):.2f} g/L/d "
      f"(reference {gpld(r['baseline_slope']):.2f})")

# Hop creep, on the blocks themselves: the gas phase of this bench passes a step of
# the generation through the 2-h transfer and the debt of the nucleation, so it
# never shows a new line within 3 h. Blocks: a nucleation decaying with 40 min,
# alone and on top of a level of 0.012 mol per block (+0.8 g/L/d in 100 L); noise
# 0.0015 mol (sigma_block 0.003 mol). The window must be about the same.
random.seed(11)
sb = 0.003
nucl = [0.03 * math.exp(-i / 4.0) for i in range(18)]
noise = [random.gauss(0.0, sb / 2) for _ in range(18)]
j0, on0, _ = ne.settle_index([a + e for a, e in zip(nucl, noise)], 0, nucl[0], sb)
creep = [a + 0.012 + e for a, e in zip(nucl, noise)]
j, on, post = ne.settle_index(creep, 0, max(creep), sb)
check("nucleation estimate: hop creep (+0.012 mol per block for good) settles on a new rate, same window",
      on0 == ne.SETTLED_REFERENCE and on == ne.SETTLED_NEW_LINE and j is not None and abs(j - j0) <= 1
      and abs(post - 0.012) < 0.003,
      f"window {j * 10 if j is not None else 'none'} min ({on}), without the creep {j0 * 10} min ({on0}), "
      f"mean excess after {post:.4f} mol per block")

# A tail that keeps falling is not a new line: it settles on the reference, when it gets there.
tail = [0.03 * math.exp(-i / 5.0) for i in range(18)]
j, on, post = ne.settle_index(tail, 0, tail[0], 0.001)
check("nucleation estimate: a slow decaying tail is not taken for a new rate",
      on == ne.SETTLED_REFERENCE and j is not None and tail[j] < 0.003,
      f"window {j * 10 if j is not None else 'none'} min, {on}, block there {tail[j]:.4f} mol")

# With the 2-h transfer of the batch 160 a step of the generation reaches the gas
# phase as a rise lasting hours: not a line within the 3 h.
r = nuc_run(0.0, 90, 0.0005, step_gpld=3.0)["res"]
check("nucleation estimate: not settled in 3 h (generation up by 3 g/L/d, 2-h transfer)",
      r["quality"] == ne.NOT_SETTLED and math.isnan(r["estimated_min"]) and r["after"] > 0.0,
      f"largest block {r['peak_block']:.3f} mol, sigma_block {r['block_sigma']:.4f} mol, "
      f"excess {r['inside'] + r['after']:.3f} mol, {r['quality']}")

r = nuc_run(0.27, 90, 0.001, ramp_gpld_per_h=2.0)["res"]
check("nucleation estimate: not settled in 3 h (generation rising 2 g/L/d per hour)",
      r["quality"] == ne.NOT_SETTLED and math.isnan(r["estimated_min"]) and r["after"] > 0.0,
      f"largest block {r['peak_block']:.3f} mol, sigma_block {r['block_sigma']:.4f} mol, observed {r['observed_min']:.0f} min, "
      f"excess {r['inside'] + r['after']:.3f} mol, {r['quality']}")

o = nuc_run(0.27, 90, 0.001, task_min_before=55)
r = o["res"]
check("nucleation estimate: no baseline (a Dump 55 min before the dry hop)",
      r["quality"] == ne.NO_BASELINE and r["reason"] == "task in reference" and r["observed_min"] == 0.0,
      f"{r['quality']} ({r['reason']})")

r = nuc_run(0.27, 90, 0.001, task_min_before=75)["res"]
check("nucleation estimate: a task before the reference does not spoil it",
      r["quality"] == ne.OK, f"{r['quality']}, window {r['estimated_min']:.0f} min")

r = nuc_run(0.27, 90, 0.001, disturb_at_min=60)["res"]
check("nucleation estimate: interrupted during the observation (setpoint change)",
      r["quality"] == ne.INTERRUPTED and r["reason"] == "setpoint change" and math.isnan(r["estimated_min"])
      and 50 < r["observed_min"] < 70,
      f"{r['quality']} ({r['reason']}) after {r['observed_min']:.0f} min, excess so far "
      f"{r['inside'] + r['after']:.3f} mol")

o = nuc_run(0.27, 90, 0.001, reboot_min_before=20)
r = o["res"]
check("nucleation estimate: no baseline (buffer restarted 20 min before the task)",
      r["quality"] == ne.NO_BASELINE and r["observed_min"] == 0.0 and not o["ref"]["ok"],
      f"{r['quality']} ({r['reason']})")

o = nuc_run(0.27, 90, 0.001, step_in_reference=True)
r = o["res"]
check("nucleation estimate: no baseline (external step in the reference)",
      r["quality"] == ne.NO_BASELINE and r["reason"] == "external step" and r["observed_min"] == 0.0,
      f"{r['quality']} ({r['reason']})")

r = nuc_run(0.27, 90, 0.001, vent_in_task=True)["res"]
check("nucleation estimate: vented (fermenter open during the task)",
      r["quality"] == ne.VENTED and r["observed_min"] == 0.0 and math.isnan(r["estimated_min"]),
      f"{r['quality']}")

# 16. Dump (1) and Gas (2) windows in the produced-CO2 integral
# (updateCO2MolsProducedPerLiter, docs/dissolved-co2.md, section 4). While the
# window is open (Gas: with the nucleation window) the change of the gas phase
# is not counted; D is not counted in the half-life either (there it moves
# only against the gas phase), but is in the equilibrium and the initial state
# (Henry: the pressure going back undoes it). The dissolved CO2 that leaves
# with a dump is taken out of the baseline. Each window boundary samples at
# once, without waiting for the throttle. "Before": the window counted, and
# in equilibrium the Henry samples kept the volume of before the dump.
class Integral:
    """updateCO2MolsProducedPerLiter: mol/L credited, debt (mol)."""

    def __init__(self, fw, every=1, before=False, at_boundary=True, freeze_total=False):
        self.fw, self.every, self.before, self.at_boundary = fw, every, before, at_boundary
        self.freeze_total = freeze_total   # the alternative: D not counted in equilibrium either
        self.lg, self.ld = fw.fer.measured_gas(), fw.d
        self.per_l = self.debt = self.discarded = 0.0
        self.k = 0

    def sample(self, window):
        g, d = self.fw.fer.measured_gas(), self.fw.d
        dg, dd = g - self.lg, d - self.ld
        self.lg, self.ld = g, d
        delta = dg + dd
        if window:
            count_d = self.fw.state in (1, 2) and not self.freeze_total
            self.discarded += dg + (0.0 if count_d else dd)
            delta = dd if count_d else 0.0
        if delta < 0:
            self.debt -= delta
        else:
            pay = min(delta, self.debt)
            self.debt -= pay
            self.per_l += (delta - pay) / self.fw.fer.app_v()

    def removed(self, mols):
        if not self.before:
            self.ld -= mols
            self.discarded -= mols

    def tick(self, fw):
        self.k += 1
        if self.k % self.every == 0:
            self.sample(not self.before and fw.task in (1, 2))

    def boundary(self):
        # Right before the task changes: ends a Dump/Gas window, or counts what
        # came before one.
        if not self.before and self.at_boundary:
            self.sample(self.fw.task in (1, 2))
            self.k = 0


def window_start(fw, integ, task):
    integ.boundary()
    fw.task = task


def window_end(fw, integ):
    integ.boundary()
    fw.task, fw.last_task = 0, fw.now


def window_fermenter(state, gen, beer=100.0, headspace=30.0, temp=20.0, threshold=1.0, tau_h=2.0, pin=False):
    fer = Fermenter(beer=beer, headspace=headspace, temp=temp, threshold=threshold, tau_h=tau_h)
    fw = Firmware(fer, state=state)
    if pin:
        fw.set_state = lambda *args: None  # the state stays (equilibrium at rest)
    fw.d = fer.dissolved
    fer.gen_gpld = gen
    run(fw, 12 * 3600 if state == 1 else 3600)
    return fer, fw


def dump_run(state, gen, before=False, dump=True, every=1, end_after_s=5 * 60, at_boundary=True):
    # 60 L at 2 C and 1.9 bar, headspace 31 L: 0.4 L taken out at min 1 of the
    # task. The gas expands; the firmware keeps the old headspace until the end
    # (applyDumpWindowHeadspaceRecalc), then scales D by the volume.
    fer, fw = window_fermenter(state, gen, beer=60.0, headspace=31.0, temp=2.0, threshold=1.9)
    integ = Integral(fw, every, before, at_boundary)
    run(fw, 3600, each=integ.tick)                     # production before
    if dump:
        v0 = fer.v
        window_start(fw, integ, 1)
        fer.hs_applied = fer.vh
        run(fw, 60, each=integ.tick)
        fer.dissolved *= (fer.v - 0.4) / fer.v
        tk = fer.t + 273.15
        n_abs = (fer.p + PATM) * fer.vh / (R * tk)
        fer.v -= 0.4
        fer.vh += 0.4
        fer.p = n_abs * R * tk / fer.vh - PATM
        run(fw, end_after_s - 60, each=integ.tick)
        fer.hs_applied = None
        ratio = fer.v / v0
        d_before = fw.d
        if fw.state in (0, 3):
            fw.d *= ratio
        elif not before:
            fw.hs = [(t, h * ratio) for t, h in fw.hs]
            fw.d *= ratio
        integ.removed(d_before - fw.d)
        fw.base = None
        window_end(fw, integ)
    else:
        run(fw, end_after_s, each=integ.tick)
    run(fw, 86400, each=integ.tick)                    # production after
    return integ


def gas_run(state, gen, mols, before=False, task=True, tau_h=2.0, pin=False, freeze_total=False):
    # 100 L at 20 C, headspace 30 L; mols > 0 injected, < 0 purged at min 1 of
    # a 5-min task; nucleation window 30 min.
    fer, fw = window_fermenter(state, gen, tau_h=tau_h, pin=pin)
    if before:
        fw.task_rule_before = True
    integ = Integral(fw, before=before, freeze_total=freeze_total)
    run(fw, 3600, each=integ.tick)
    if task:
        window_start(fw, integ, 2)
    run(fw, 60, relief=not task, each=integ.tick)
    fer.n += mols
    run(fw, 34 * 60, relief=not task, each=integ.tick)
    if task:
        window_end(fw, integ)
    run(fw, 2 * 86400, each=integ.tick)
    return integ


def ppl(per_l):
    return per_l * 0.444 * 100     # SG points from mol/L


def window_production(gen, minutes):
    return gen / M * minutes / 1440   # mol/L


def window_case(name, ref, new, old, lost, tol):
    err = new.per_l - ref.per_l + lost
    check(name, abs(ppl(err)) < tol and new.debt < 0.05,
          f"error {ppl(err):+.3f} pt (window production {-ppl(lost):+.3f} discounted), debt {new.debt:.3f} mol, "
          f"window {new.discarded:+.3f} mol; before {ppl(old.per_l - ref.per_l + lost):+.3f} pt, debt {old.debt:.3f}")


# Dump of 0.4 L: half-life without production, equilibrium at 5 g/L/d. The
# half-life keeps up to the deadband (0.05 mol) of the gas that comes out of
# the beer after the pressure drop: it is credited (~0.02 pt).
for state, gen, name in ((0, 0.0, "half-life"), (1, 5.0, "equilibrium, 5 g/L/d")):
    window_case(f"dump in {name}: production per liter unchanged",
                dump_run(state, gen, dump=False), dump_run(state, gen), dump_run(state, gen, before=True),
                window_production(gen, 5), 0.03)

# Gas in half-life: purge and injection without production, injection with
# 0.3 g/L/d before and after the task.
for gen, mols, what in ((0.0, -0.8, "purge"), (0.0, 1.3, "injection"), (0.3, 1.3, "injection")):
    window_case(f"gas {what} {mols:+.1f} mol in half-life ({gen:g} g/L/d): production per liter unchanged",
                gas_run(0, gen, 0.0, task=False), gas_run(0, gen, mols), gas_run(0, gen, mols, before=True),
                window_production(gen, 35), 0.03)


# Limitation (information): a purge in half-life with production (the beer
# absorbs back up to Henry with produced CO2 the half-life does not see).
ref = gas_run(0, 0.3, 0.0, task=False)
lost = window_production(0.3, 35)
print(f"INFO  gas purge -0.8 mol in half-life (0.3 g/L/d): error "
      f"{ppl(gas_run(0, 0.3, -0.8).per_l - ref.per_l + lost):+.3f} pt "
      f"(before {ppl(gas_run(0, 0.3, -0.8, before=True).per_l - ref.per_l + lost):+.3f})")


# Gas in equilibrium (the transfer is taken as immediate): gas phase frozen in
# the window, D counted (chosen) against the whole total frozen. Error with
# the debt left (production it will not count). Freezing the total is right
# only when the transfer ends inside the window: a fast desorption after a
# purge. When the transfer goes on after the window (2 h measured in batch
# 160), the Henry jump discarded in the window comes back as debt or credit.
def eq_error(gen, mols, tau_h, freeze_total=False, before=False):
    ref = gas_run(1, gen, 0.0, task=False, tau_h=tau_h, pin=True)
    r = gas_run(1, gen, mols, tau_h=tau_h, pin=True, freeze_total=freeze_total, before=before)
    return ppl(r.per_l - ref.per_l + window_production(gen, 35)) - pts(r.debt - ref.debt, 100.0)


worst = {False: 0.0, True: 0.0}
for gen, mols, tau_h, what in ((5.0, -0.8, 0.1, "purge, active, fast desorption"),
                               (5.0, -0.8, 2.0, "purge, active"),
                               (5.0, 1.3, 2.0, "injection, active"),
                               (0.0, 1.3, 24.0, "injection at rest, slow dissolution")):
    errors = {ft: eq_error(gen, mols, tau_h, ft) for ft in (False, True)}
    for ft in errors:
        worst[ft] = max(worst[ft], abs(errors[ft]))
    print(f"INFO  gas {what} ({mols:+.1f} mol, {gen:g} g/L/d, tau {tau_h:g} h) in equilibrium: "
          f"gas frozen {errors[False]:+.3f} pt, total frozen {errors[True]:+.3f} pt, "
          f"before {eq_error(gen, mols, tau_h, before=True):+.3f} pt")
check("gas in equilibrium: freezing the gas phase bounds the error better than the total",
      worst[False] < worst[True],
      f"largest error {worst[False]:.3f} pt (gas frozen) against {worst[True]:.3f} (total frozen)")

# The window ends between two samples (throttle 5 min here, 30 s in the
# firmware; end 2 min after the last sample): the boundary sample takes the
# step, otherwise the next sample would count it.
ref = dump_run(1, 5.0, dump=False, every=5, end_after_s=7 * 60)
new = dump_run(1, 5.0, every=5, end_after_s=7 * 60)
late = dump_run(1, 5.0, every=5, end_after_s=7 * 60, at_boundary=False)
lost = window_production(5.0, 7)
check("dump window ending between samples: step taken at the boundary",
      abs(ppl(new.per_l - ref.per_l + lost)) < 0.02 and new.debt < 0.01,
      f"error {ppl(new.per_l - ref.per_l + lost):+.3f} pt; without the boundary sample "
      f"{ppl(late.per_l - ref.per_l + lost):+.3f} pt")

print(f"\n{sum(c for _, c in results)}/{len(results)} passed")
raise SystemExit(0 if all(c for _, c in results) else 1)
