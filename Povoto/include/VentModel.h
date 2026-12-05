#pragma once
#include <math.h>
#include <new>
#include <stdint.h>

// Direct venting model (docs/vent.md). Pure functions; tests/vent_model.py is
// a line-by-line Python mirror used by tests/vent_bench.py and
// tests/venting_fit.py: keep both in step.
// Units: pressures in bar (gauge or absolute as named), temperatures in K,
// volumes in L, times in s, moles in mol.
namespace VentModel {

constexpr double R = 0.0831446;    // bar*L/(mol*K)
constexpr double V_REF = 100.0;    // L: the stored curve is tau for 100 L of air at 20 C
constexpr double T_REF = 293.15;   // K
constexpr double GAMMA_AIR = 1.40;
constexpr double GAMMA_CO2 = 1.29;
constexpr double M_AIR = 28.96;
constexpr double M_CO2 = 44.01;
constexpr int SIMPSON_INTERVALS = 8; // even; 16 changes the fit by < 1e-4 relative

// Flow curve of the valve and its outlet ("K-beta model"), measured with air on the empty
// fermenter by the venting test: tau(P) = k / psi_eff(P) (s) is the time constant of the absolute
// pressure of V_REF litres of air at T_REF, P in gauge bar. psi_eff is the flow function of the
// pair in series, see seriesPsi(): k is the capacity of the valve nozzle and beta the resistance
// that holds the flow after it. There is no t0: the opening delay of the valve is taken equal to
// its closing delay (the real t0, probably within +-20 ms, is +-1% of the moles of a 2 s vent).
// pMin..pMax only say where the test measured it: the model is physical, with no range.
struct Curve {
  float k;        // s
  float beta;     // outlet resistance, (pm^2 - patm^2) / patm = beta n^2 (n: flow in units of p_up psi)
  float pMin, pMax;
  uint32_t epoch; // local NTP time of the test it came from (0 = default curve)
} __attribute__((packed));

// Ideal-nozzle flow function for the downstream/upstream pressure ratio r.
inline double nozzlePsi(double gamma, double r) {
  const double critical = pow(2.0 / (gamma + 1.0), gamma / (gamma - 1.0));
  if (r <= critical)
    return sqrt(gamma) * pow(2.0 / (gamma + 1.0), (gamma + 1.0) / (2.0 * (gamma - 1.0)));
  r = fmin(r, 1.0);
  return sqrt(fmax(0.0, 2.0 * gamma / (gamma - 1.0) * (pow(r, 2.0 / gamma) - pow(r, (gamma + 1.0) / gamma))));
}

// Effective flow function of the valve and its outlet (silencer) in series.
// The valve is an ideal nozzle, molar flow ~ pUp psi(r) with r = pm / pUp, pm the pressure between
// the valve and the outlet. The outlet is a dissipative restriction without choking,
// (pm^2 - patm^2) / patm = beta n^2 (n in the units of pUp psi). The same flow goes through both:
// pUp^2 patm beta psi(r)^2 = pUp^2 r^2 - patm^2, one root in (patm / pUp, 1); found by Newton with
// bisection fallback (about 5 iterations). Returns psi(r); NAN when pUp <= patm or beta <= 0.
inline double seriesPsi(double pUp, double patm, double beta, double gamma) {
  if (!(pUp > patm) || !(beta > 0.0)) return NAN;
  const double crit = pow(2.0 / (gamma + 1.0), gamma / (gamma - 1.0));
  const double psiC2 = gamma * pow(2.0 / (gamma + 1.0), (gamma + 1.0) / (gamma - 1.0));
  const double c = 2.0 * gamma / (gamma - 1.0);
  const double pu2 = pUp * pUp, pa2 = patm * patm;
  double lo = patm / pUp, hi = 1.0;
  double r = fmin(fmax(sqrt(pa2 + patm * beta * pu2 * psiC2) / pUp, lo), hi);
  for (int i = 0; i < 60; ++i) {
    double psi2 = psiC2, dpsi2 = 0.0;
    if (r > crit) {
      const double u = pow(r, 1.0 / gamma);
      psi2 = c * (u * u - r * u);
      dpsi2 = c * (2.0 * u * u / (gamma * r) - (1.0 + 1.0 / gamma) * u);
    }
    const double f = patm * beta * pu2 * psi2 - (pu2 * r * r - pa2);
    const double df = patm * beta * pu2 * dpsi2 - 2.0 * pu2 * r;
    if (f > 0.0) lo = r; else hi = r;
    double next = df != 0.0 ? r - f / df : 0.5 * (lo + hi);
    if (!(next > lo && next < hi)) next = 0.5 * (lo + hi);
    const bool done = fabs(next - r) < 1e-12;
    r = next;
    if (done) break;
  }
  double psi2 = psiC2;
  if (r > crit) {
    const double u = pow(r, 1.0 / gamma);
    psi2 = c * (u * u - r * u);
  }
  return sqrt(fmax(0.0, psi2));
}

constexpr double TAU_MIN_GAUGE = 0.005; // bar: lowest gauge pressure tau is evaluated at

// tau at a gauge pressure: k / psi_eff(P), air, V_REF, T_REF.
inline double tauRef(const Curve &c, double pGauge, double patm) {
  const double psi = seriesPsi(fmax(pGauge, TAU_MIN_GAUGE) + patm, patm, (double)c.beta, GAMMA_AIR);
  return psi > 0.0 ? (double)c.k / psi : NAN;
}

// C_air(P), mol*K^0.5/(s*bar): molar air flow = C_air * P_abs / sqrt(T).
inline double flowConstantAir(const Curve &c, double pGauge, double patm) {
  const double tau = tauRef(c, pGauge, patm);
  return tau > 0.0 ? V_REF / (R * sqrt(T_REF) * tau) : NAN;
}

// CO2/air molar flow at the same pressures and temperature: sqrt(M_air / M_CO2) (the valve and the
// outlet both go with 1/sqrt(M)) times the ratio of the nozzle functions of the pair (gamma 1.29 / 1.40).
// 0.80-0.81 with the silencer; 0.788 (choked) to 0.796 (0.5 bar) for the valve alone.
inline double co2AirRatio(double beta, double pGauge, double patm) {
  const double pUp = pGauge + patm;
  const double psiAir = seriesPsi(pUp, patm, beta, GAMMA_AIR);
  if (!(psiAir > 0.0)) return sqrt(M_AIR / M_CO2);
  return sqrt(M_AIR / M_CO2) * seriesPsi(pUp, patm, beta, GAMMA_CO2) / psiAir;
}

// Second virial coefficient of CO2 (L/mol), Tsonopoulos correlation
// (-0.129 L/mol at 20 C).
inline double co2SecondVirial(double tKelvin) {
  const double tc = 304.13, pc = 73.77, omega = 0.224;
  const double tr = tKelvin / tc;
  const double f0 = 0.1445 - 0.330 / tr - 0.1385 / (tr * tr) - 0.0121 / (tr * tr * tr) - 0.000607 / pow(tr, 8);
  const double f1 = 0.0637 + 0.331 / (tr * tr) - 0.423 / (tr * tr * tr) - 0.008 / pow(tr, 8);
  return (f0 + omega * f1) * R * tc / pc;
}

// Compressibility of CO2, Z = 1 + B P / (R T): 0.992 at 0.5 bar gauge, 0.985 at 1.9 bar.
inline double co2Z(double pAbs, double tKelvin) {
  return 1.0 + co2SecondVirial(tKelvin) * pAbs / (R * tKelvin);
}

inline double logMean(double a, double b) {
  if (!(a > 0.0) || !(b > 0.0)) return NAN;
  if (fabs(a - b) < 1e-9 * a) return 0.5 * (a + b);
  return (a - b) / log(a / b);
}

// sqrt(T0 / T) at the mean pressure of a polytropic expansion from pOn.
inline double coolingFactor(double pOnAbs, double pMeanAbs, double exponent) {
  if (!(exponent >= 1.0) || !(pMeanAbs > 0.0)) return 1.0;
  return pow(pOnAbs / pMeanAbs, (exponent - 1.0) / (2.0 * exponent));
}

// ----- Air in the headspace (docs/vent.md, section 4) -----
// Early in a batch the headspace still holds the air of the filling: the vented gas is a mixture
// of air (mole fraction airFraction) and CO2. Molar mass and gamma by mole fraction (cv weighted),
// Z only on the CO2 part (B of air ~ -0.008 L/mol, cross virial ignored). The vapor stays as for
// pure CO2 (counted with the CO2 flow, fraction y discounted afterwards). airFraction 0 gives
// exactly the CO2 functions.
inline double mixtureMolarMass(double airFraction) {
  return airFraction * M_AIR + (1.0 - airFraction) * M_CO2;
}

inline double mixtureGamma(double airFraction) {
  const double cv = airFraction / (GAMMA_AIR - 1.0) + (1.0 - airFraction) / (GAMMA_CO2 - 1.0);
  return 1.0 + 1.0 / cv;
}

inline double gasZ(double pAbs, double tKelvin, double airFraction) {
  const double z = co2Z(pAbs, tKelvin);
  return airFraction > 0.0 ? 1.0 + (1.0 - fmin(airFraction, 1.0)) * (z - 1.0) : z;
}

// Mixture/air molar flow at the same pressures and temperature (co2AirRatio for airFraction 0).
inline double gasAirRatio(double beta, double pGauge, double patm, double airFraction) {
  if (!(airFraction > 0.0)) return co2AirRatio(beta, pGauge, patm);
  const double x = fmin(airFraction, 1.0);
  const double pUp = pGauge + patm;
  const double scale = sqrt(M_AIR / mixtureMolarMass(x));
  const double psiAir = seriesPsi(pUp, patm, beta, GAMMA_AIR);
  if (!(psiAir > 0.0)) return scale;
  return scale * seriesPsi(pUp, patm, beta, mixtureGamma(x)) / psiAir;
}

// Effective flow constant of the headspace gas: C_air * ratio / sqrt(Z) * level (CO2 with airFraction 0).
inline double co2FlowConstant(const Curve &c, double level, double pGauge, double patm, double tKelvin,
                              double airFraction = 0.0) {
  return flowConstantAir(c, pGauge, patm) * gasAirRatio((double)c.beta, pGauge, patm, airFraction) /
      sqrt(gasZ(pGauge + patm, tKelvin, airFraction)) * level;
}

struct VentCount {
  double moles;      // total moles out of the fermenter (CO2 + air + vapor)
  double pMeanGauge; // log mean of the absolute pressures at opening and closing
  double cooling;    // sqrt(T0 / T) at the mean pressure
  double flowConstant;
};

// Moles out of one vent: C(P_mean) * P_mean / sqrt(T) * cooling * t, C of the headspace gas
// (airFraction of air, the rest CO2). pCloseGauge is the pressure read right after closing (gas
// still cold).
inline VentCount ventMoles(const Curve &c, double level, double openSeconds, double pOnGauge,
                           double pCloseGauge, double patm, double tGasKelvin, double exponent,
                           double airFraction = 0.0) {
  VentCount out = {0.0, NAN, NAN, NAN};
  const double pOn = pOnGauge + patm, pClose = pCloseGauge + patm;
  const double pMean = logMean(pOn, pClose);
  if (!(pMean > patm) || !(tGasKelvin > 0.0)) return out;
  out.pMeanGauge = pMean - patm;
  out.cooling = coolingFactor(pOn, pMean, exponent);
  out.flowConstant = co2FlowConstant(c, level, out.pMeanGauge, patm, tGasKelvin, airFraction);
  const double seconds = fmax(0.0, openSeconds);
  out.moles = out.flowConstant * pMean / sqrt(tGasKelvin) * out.cooling * seconds;
  if (!isfinite(out.moles) || out.moles < 0.0) out.moles = 0.0;
  return out;
}

// Opening time for the headspace gas to settle from pOn to pTarget (gauge).
inline double ventSeconds(const Curve &c, double level, double headspace, double pOnGauge,
                          double pTargetGauge, double patm, double tGasKelvin, double exponent,
                          double airFraction = 0.0) {
  const double pOn = pOnGauge + patm, pTarget = pTargetGauge + patm;
  if (!(headspace > 0.0) || !(pTarget < pOn) || !(pTarget > 0.5 * patm) || !(tGasKelvin > 0.0)) return NAN;
  const double moles = headspace / (R * tGasKelvin) *
      (pOn / gasZ(pOn, tGasKelvin, airFraction) - pTarget / gasZ(pTarget, tGasKelvin, airFraction));
  const double pMean = logMean(pOn, pTarget);
  const double rate = co2FlowConstant(c, level, pMean - patm, patm, tGasKelvin, airFraction) * pMean /
      sqrt(tGasKelvin) * coolingFactor(pOn, pMean, exponent);
  return rate > 0.0 ? moles / rate : NAN;
}

// Settled pressure after a polytropic drop (same as adjustedPressureForPostRelief).
inline double isothermalAfter(double pOnGauge, double pReadGauge, double patm, double exponent) {
  const double pOn = pOnGauge + patm, pRead = pReadGauge + patm;
  return pOn * pow(pRead / pOn, 1.0 / exponent) - patm;
}

// Headspace that loses `moles` of its gas between two settled pressures.
inline double apparentHeadspace(double moles, double pOnGauge, double pAfterIsoGauge, double patm,
                                double tGasKelvin, double airFraction = 0.0) {
  const double pOn = pOnGauge + patm, pAfter = pAfterIsoGauge + patm;
  const double delta = pOn / gasZ(pOn, tGasKelvin, airFraction) - pAfter / gasZ(pAfter, tGasKelvin, airFraction);
  return delta > 0.0 ? moles * R * tGasKelvin / delta : NAN;
}

// ----- Post-relief exponent (docs/vent.md, section 1; docs/venting-test.md, section 2) -----
// The reading right after closing (VENT_CLOSE_READING_MS) is taken to the settled pressure through a
// polytropic exponent n. The venting test measures n of every release with the same reading; as a fraction
// of the adiabatic one, phi = (n - 1) / (gamma - 1), it is a line in the pressure:
//   phi = a + b P         (c = 0: P is the reading right after closing, gauge bar; the tests since 05/12/2026,
//                          8 s openings each after 7 min of settling; t is ignored)
//   phi = a + b P + c t   (c != 0, the tests before: P the mean of the settled pressures before and after, t the
//                          real opening, s)
// P and t are held at the edges of the range of the test (no extrapolation) and phi is clamped. For the gas of
// the headspace n = 1 + (gamma_gas - 1) phi (first order of the energy balance of the gas left in the
// headspace), gamma of the air/CO2 mixture while air is left. Without a valid fit the reserve exponent is used.
struct ExponentFit {
  float a, b, c;          // phi = a + b P + c t (b per bar, c per s)
  float seA, seB, seC;    // standard errors (NAN = typed)
  float rms;              // rms residual of phi in the fit (NAN = typed)
  float pMin, pMax;       // gauge bar: range of P where the test measured it
  float tMin, tMax;       // s: range of t
  uint16_t delayMs;       // median reading delay after closing in the test (0 = unknown)
  uint8_t count;          // releases in the fit (0 = typed)
  uint8_t reserved;
  uint32_t epoch;         // local NTP time of the test (or of the edit)
} __attribute__((packed));

constexpr double PHI_MIN = 0.2, PHI_MAX = 1.3;
constexpr uint8_t EXPONENT_RESERVE = 0, EXPONENT_CURVE = 1, EXPONENT_EDGE = 2;

inline const char *exponentSourceName(uint8_t source) {
  return source == EXPONENT_CURVE ? "curve" : source == EXPONENT_EDGE ? "curve-edge" : "reserve";
}

// phi of the pressure only (c = 0): P is the reading right after closing, one pass, t ignored.
inline bool pressureOnlyFit(const ExponentFit &f) { return f.c == 0.0f; }

inline bool validExponentFit(const ExponentFit &f) {
  if (!isfinite(f.a) || !isfinite(f.b) || !isfinite(f.c)) return false;
  if (!(f.pMin >= 0.0f && f.pMax > f.pMin + 0.05f && f.pMax <= 4.0f)) return false;
  const bool pOnly = pressureOnlyFit(f);
  if (!pOnly && !(f.tMin > 0.0f && f.tMax > f.tMin + 0.5f && f.tMax <= 120.0f)) return false;
  // phi inside the clamp somewhere in the range (else the fit says nothing)
  const double mid = (double)f.a + f.b * 0.5 * (f.pMin + f.pMax) + (pOnly ? 0.0 : f.c * 0.5 * (f.tMin + f.tMax));
  return mid > PHI_MIN && mid < PHI_MAX;
}

struct ExponentValue {
  double n;      // exponent used
  double phi;    // fraction of the adiabatic (NAN with the reserve)
  uint8_t source; // EXPONENT_*
};

// n at the pressure pGauge (P of the fit) and the opening seconds; gamma of the headspace gas.
inline ExponentValue exponentAt(const ExponentFit &f, double gamma, double pGauge, double seconds, double reserve) {
  const bool pOnly = pressureOnlyFit(f);
  if (!validExponentFit(f) || !isfinite(pGauge) || (!pOnly && !isfinite(seconds)) || !(gamma > 1.0))
    return {reserve, NAN, EXPONENT_RESERVE};
  const double p = fmin(fmax(pGauge, (double)f.pMin), (double)f.pMax);
  const double t = pOnly ? 0.0 : fmin(fmax(seconds, (double)f.tMin), (double)f.tMax);
  const double raw = (double)f.a + f.b * p + (pOnly ? 0.0 : f.c * t);
  const double phi = fmin(fmax(raw, PHI_MIN), PHI_MAX);
  const bool edge = p != pGauge || (!pOnly && t != seconds) || phi != raw;
  return {1.0 + (gamma - 1.0) * phi, phi, edge ? EXPONENT_EDGE : EXPONENT_CURVE};
}

// Reading right after closing of a vent from p_on to the settled pTarget with the exponent n (to plan a vent).
inline double closeReadingFor(double pOnGauge, double pTargetGauge, double patm, double n) {
  const double on = pOnGauge + patm;
  return on * pow((pTargetGauge + patm) / on, n) - patm;
}

// Exponent of a vent. Pressure-only fit: P is the reading after closing (one pass). Otherwise P is the mean of
// P_on and the settled pressure, which depends on n (two passes from the reserve).
inline ExponentValue postReliefExponent(const ExponentFit &f, double gamma, double pOnGauge, double pReadGauge,
                                        double seconds, double patm, double reserve) {
  ExponentValue out = {reserve, NAN, EXPONENT_RESERVE};
  if (!validExponentFit(f)) return out;
  if (pressureOnlyFit(f)) return exponentAt(f, gamma, pReadGauge, seconds, reserve);
  double settled = isothermalAfter(pOnGauge, pReadGauge, patm, reserve);
  for (int i = 0; i < 2; ++i) {
    out = exponentAt(f, gamma, 0.5 * (pOnGauge + settled), seconds, reserve);
    settled = isothermalAfter(pOnGauge, pReadGauge, patm, out.n);
  }
  return out;
}

// Selection of the releases of the venting test for the fit of phi (docs/venting-test.md, sections 2 and 8). Tests
// since 05/12/2026: the phi openings only (8 s, each after 7 min of settling). Tests before (their table and CSV):
// level releases of 1.5-8 s with P1 above 0.35 bar, not the first of a stage, P_close known.
constexpr double PHI_FIT_MIN_SECONDS = 1.5, PHI_FIT_MAX_SECONDS = 8.5, PHI_FIT_MIN_P1 = 0.35;
constexpr int PHI_FIT_MIN_COUNT = 8, PHI_FIT_MIN_LEVELS = 3;
constexpr double PHI_FIT_MIN_SPAN = 0.6; // bar: span of P

// Exponent of one release, ln(Pclose/P1) / ln(P2/P1) (absolute), without limits (NAN when undefined).
inline double rawReleaseExponent(double p1Gauge, double pCloseGauge, double p2Gauge, double patm) {
  const double num = log((pCloseGauge + patm) / (p1Gauge + patm));
  const double den = log((p2Gauge + patm) / (p1Gauge + patm));
  if (!isfinite(num) || !isfinite(den) || den == 0.0) return NAN;
  return num / den;
}

struct PhiSample { float pClose, t, phi; };

// Unweighted least squares of phi = a + b P, P = the reading right after closing (c = 0, the pressure-only form);
// standard errors from s^2 (X'X)^-1. Fills the coefficients, errors, rms, count and ranges (t: information only);
// false when singular or fewer than 4 samples.
inline bool fitExponent(const PhiSample *s, int n, ExponentFit &out) {
  if (n < 4) return false;
  double sx = 0.0, sxx = 0.0, sy = 0.0, sxy = 0.0;
  for (int i = 0; i < n; ++i) {
    const double x = s[i].pClose;
    sx += x; sxx += x * x; sy += s[i].phi; sxy += x * s[i].phi;
  }
  const double det = n * sxx - sx * sx;
  if (!(fabs(det) > 1e-9)) return false;
  const double b = (n * sxy - sx * sy) / det, a = (sy - b * sx) / n;
  if (!isfinite(a) || !isfinite(b)) return false;
  double sse = 0.0;
  float pMin = INFINITY, pMax = -INFINITY, tMin = INFINITY, tMax = -INFINITY;
  for (int i = 0; i < n; ++i) {
    const double e = s[i].phi - (a + b * s[i].pClose);
    sse += e * e;
    pMin = fminf(pMin, s[i].pClose);
    pMax = fmaxf(pMax, s[i].pClose);
    tMin = fminf(tMin, s[i].t);
    tMax = fmaxf(tMax, s[i].t);
  }
  const double s2 = sse / (n - 2);
  out.a = (float)a;
  out.b = (float)b;
  out.c = 0.0f;
  out.seA = (float)sqrt(fmax(0.0, s2 * sxx / det));
  out.seB = (float)sqrt(fmax(0.0, s2 * n / det));
  out.seC = NAN;
  out.rms = (float)sqrt(sse / n);
  out.pMin = pMin;
  out.pMax = pMax;
  out.tMin = tMin;
  out.tMax = tMax;
  out.count = (uint8_t)(n > 255 ? 255 : n);
  return true;
}

// ----- Venting test fit -----

// Polytropic exponent of one release, ln(Pclose/P1) / ln(P2/P1) (absolute);
// fallback outside 1.0-1.67.
inline double releaseExponent(double p1Gauge, double pCloseGauge, double p2Gauge, double patm, double fallback) {
  const double m = rawReleaseExponent(p1Gauge, pCloseGauge, p2Gauge, patm);
  if (!isfinite(m)) return fallback;
  return (m >= 1.0 && m <= 1.67) ? m : fallback;
}

// S so that t = k S for one release from the settled P1 to the settled P2 (Simpson over the
// settled pressure): the time is the integral of tau(P) g dP, tau = k / psi_eff.
inline double releaseIntegral(double volume, double t0Kelvin, double p1Gauge, double p2Gauge, double patm,
                              double exponent, bool co2, double beta) {
  const double p1 = p1Gauge + patm, p2 = p2Gauge + patm;
  const double scale = volume / V_REF * sqrt(T_REF / t0Kelvin);
  const int n = SIMPSON_INTERVALS;
  const double h = (p1 - p2) / n;
  double total = 0.0;
  for (int i = 0; i <= n; ++i) {
    const double pIso = p2 + i * h;
    const double x = pIso / p1;
    const double pAbs = p1 * pow(x, exponent);
    double g = sqrt(pow(x, exponent - 1.0)) / pAbs;
    if (co2) g /= sqrt(co2Z(pIso, t0Kelvin)) * co2AirRatio(beta, pAbs - patm, patm);
    const double w = (i == 0 || i == n) ? 1.0 : ((i % 2) ? 4.0 : 2.0);
    total += w * g / seriesPsi(pAbs, patm, beta, GAMMA_AIR);
  }
  return scale * total * h / 3.0;
}

struct Release {
  float seconds;   // real opening time
  float p1, pClose, p2; // gauge bar; pClose NAN = unknown
  float tempK;     // fermenter at P1
};

// Sensitivities of the release time to the settled pressures (s/bar, both
// positive): dt/dP1 and -dt/dP2 of the model above, for the curve c. They turn
// a pressure reading error into a time error (reduced chi-square of the fit).
inline void releaseSensitivities(const Curve &c, double volume, double t0Kelvin, double p1Gauge, double p2Gauge,
                                 double patm, double exponent, bool co2, double &s1, double &s2) {
  const double p1 = p1Gauge + patm, p2 = p2Gauge + patm;
  const double scale = volume / V_REF * sqrt(T_REF / t0Kelvin);
  const double x = p2 / p1;
  const double pAbs2 = p1 * pow(x, exponent);         // actual pressure when the settled one is P2
  double g2 = sqrt(pow(x, exponent - 1.0)) / pAbs2;
  double g1 = 1.0 / p1;
  if (co2) {
    g2 /= sqrt(co2Z(p2, t0Kelvin)) * co2AirRatio((double)c.beta, pAbs2 - patm, patm);
    g1 /= sqrt(co2Z(p1, t0Kelvin)) * co2AirRatio((double)c.beta, p1Gauge, patm);
  }
  s1 = scale * g1 * tauRef(c, p1Gauge, patm);
  s2 = scale * g2 * tauRef(c, pAbs2 - patm, patm);
}

// Reduced chi-square of a fit: sum r_i^2 / var_i / (n - 2), with
//   var = s1^2 (n1^2 + settle^2) + s2^2 (n2^2 + settle^2) + s2^2 zero^2 + st^2,
// n1, n2 the noise of the mean of each settled reading (bar, at least floorBar), settle the settling error of
// each reading (bar), zero the change of the sensor zero between the P1 and the P2 readings (bar, per release;
// nullptr = none) and st the timing noise (s). ~1: the model follows the data within the expected error.
constexpr int FIT_PARAMETERS = 2; // k, beta
inline double reducedChiSquare(const Curve &c, const Release *rel, const float *noise1, const float *noise2,
                               const float *residuals, const float *exponents, int count, double volume,
                               double patm, bool co2, double floorBar, double timingSeconds,
                               double settleBar = 0.0, const float *zeroBar = nullptr) {
  if (count <= FIT_PARAMETERS) return NAN;
  double sum = 0.0;
  for (int i = 0; i < count; ++i) {
    double s1, s2;
    releaseSensitivities(c, volume, rel[i].tempK, rel[i].p1, rel[i].p2, patm, exponents[i], co2, s1, s2);
    const double n1 = fmax(isfinite(noise1[i]) ? (double)noise1[i] : 0.0, floorBar);
    const double n2 = fmax(isfinite(noise2[i]) ? (double)noise2[i] : 0.0, floorBar);
    const double z = zeroBar && isfinite(zeroBar[i]) ? (double)zeroBar[i] : 0.0;
    const double settle2 = settleBar * settleBar;
    const double variance = s1 * s1 * (n1 * n1 + settle2) + s2 * s2 * (n2 * n2 + settle2) + s2 * s2 * z * z +
                            timingSeconds * timingSeconds;
    sum += (double)residuals[i] * residuals[i] / variance;
  }
  return sum / (count - FIT_PARAMETERS);
}

// Residual (s) that the extrapolated settled pressures would predict: s1 e1 - s2 e2, e = P_inf - P read
// (gauge bar). The same sign as the residual (observed - model). NAN without both P_inf.
inline double pinfPredictedResidual(const Curve &c, const Release &r, double volume, double patm, double exponent,
                                    bool co2, double pInf1, double pInf2) {
  if (!isfinite(pInf1) || !isfinite(pInf2)) return NAN;
  double s1, s2;
  releaseSensitivities(c, volume, r.tempK, r.p1, r.p2, patm, exponent, co2, s1, s2);
  return s1 * (pInf1 - r.p1) - s2 * (pInf2 - r.p2);
}

// Pearson correlation of the pairs with both values finite; NAN with fewer than 3.
inline double finiteCorrelation(const float *x, const float *y, int count) {
  double sx = 0.0, sy = 0.0;
  int n = 0;
  for (int i = 0; i < count; ++i)
    if (isfinite(x[i]) && isfinite(y[i])) { sx += x[i]; sy += y[i]; ++n; }
  if (n < 3) return NAN;
  const double mx = sx / n, my = sy / n;
  double sxy = 0.0, sxx = 0.0, syy = 0.0;
  for (int i = 0; i < count; ++i) {
    if (!isfinite(x[i]) || !isfinite(y[i])) continue;
    sxy += (x[i] - mx) * (y[i] - my);
    sxx += (x[i] - mx) * (x[i] - mx);
    syy += (y[i] - my) * (y[i] - my);
  }
  return sxx > 0.0 && syy > 0.0 ? sxy / sqrt(sxx * syy) : NAN;
}

constexpr double BETA_MIN = 0.01, BETA_MAX = 30.0; // search range of the outlet resistance
constexpr int BETA_ITERATIONS = 20;                    // golden-section steps on ln(beta): 5e-4 in ln(beta)

// Weighted least squares of t = k S for a fixed beta (closed form). False when singular.
struct ProfileFit { double sse, k; };
inline bool profileFit(const double *rows, const double *ts, const double *ws, int n, ProfileFit &out) {
  double sxx = 0.0, sxy = 0.0;
  for (int i = 0; i < n; ++i) {
    sxx += ws[i] * rows[i] * rows[i];
    sxy += ws[i] * rows[i] * ts[i];
  }
  if (!(sxx > 0.0)) return false;
  out.k = sxy / sxx;
  out.sse = 0.0;
  for (int i = 0; i < n; ++i) {
    const double e = ts[i] - out.k * rows[i];
    out.sse += ws[i] * e * e;
  }
  return isfinite(out.sse);
}

// Fit of the flow curve: t_i = k S_i(beta), S_i the release integral. For each beta the weighted
// least squares gives k in closed form; beta is found by golden-section search on ln(beta).
// A pressure reading error becomes an almost constant error in time, ~tau*sigma_P/P_abs: the weights
// are P_abs^2 (mean of P1 and P2). Fills curve.k and curve.beta, the per-release residuals (s) and
// exponents when given. False with too few releases, no memory or a singular system.
// yieldFn (optional) is called after each evaluation of beta (the fit takes seconds on the board).
inline bool fitVentingTest(const Release *rel, int count, double volume, double patm, bool co2,
                           double defaultExponent, Curve &curve, float *residuals, float *exponents,
                           void (*yieldFn)() = nullptr) {
  if (count < FIT_PARAMETERS + 2) return false;
  double *work = new (std::nothrow) double[4 * count];
  if (!work) return false;
  double *rows = work, *ts = work + count, *ws = work + 2 * count, *exps = work + 3 * count;
  for (int i = 0; i < count; ++i) {
    const Release &r = rel[i];
    exps[i] = isfinite(r.pClose) ? releaseExponent(r.p1, r.pClose, r.p2, patm, defaultExponent) : defaultExponent;
    ts[i] = r.seconds;
    const double pAbs = 0.5 * (r.p1 + r.p2) + patm;
    ws[i] = pAbs * pAbs;
  }
  bool ok = true;
  auto evaluate = [&](double beta, ProfileFit &out) {
    for (int i = 0; i < count; ++i)
      rows[i] = releaseIntegral(volume, rel[i].tempK, rel[i].p1, rel[i].p2, patm, exps[i], co2, beta);
    if (yieldFn) yieldFn();
    if (!profileFit(rows, ts, ws, count, out)) ok = false;
  };
  const double golden = (sqrt(5.0) - 1.0) / 2.0;
  double lo = log(BETA_MIN), hi = log(BETA_MAX);
  double x1 = hi - golden * (hi - lo), x2 = lo + golden * (hi - lo);
  ProfileFit f1 = {}, f2 = {};
  evaluate(exp(x1), f1);
  evaluate(exp(x2), f2);
  for (int i = 0; i < BETA_ITERATIONS && ok; ++i) {
    if (f1.sse < f2.sse) {
      hi = x2; x2 = x1; f2 = f1;
      x1 = hi - golden * (hi - lo);
      evaluate(exp(x1), f1);
    } else {
      lo = x1; x1 = x2; f1 = f2;
      x2 = lo + golden * (hi - lo);
      evaluate(exp(x2), f2);
    }
  }
  ProfileFit best = {};
  const double beta = exp(0.5 * (lo + hi));
  if (ok) evaluate(beta, best);
  if (ok) {
    curve.k = (float)best.k;
    curve.beta = (float)beta;
    for (int i = 0; i < count; ++i) {
      if (residuals) residuals[i] = (float)(ts[i] - best.k * rows[i]);
      if (exponents) exponents[i] = (float)exps[i];
    }
  }
  delete[] work;
  return ok;
}

// Default curve: the two venting tests of 22/10/2026 (E at 13:10 and F at 15:32, 130.9 L, air, with the silencer, after the
// leak repair, Patm 0.9286 bar, 0.18-2.1 bar) fitted together without t0 and without the first release of each test, each
// test with its own scale (1.000 and 0.997); k is the shape fit times the mean scale. The tests of 20-21/10/2026, made
// with a leak of ~1 mbar/min, gave a flow ~5% faster (k 81.6, beta 0.88) and are not pooled with them.
inline Curve defaultCurve() {
  return {82.8f, 1.06f, 0.18f, 2.10f, 0};
}

// tau is checked over the working pressures (0.1 to 2.3 bar), not over the measured range (only a record).
inline bool validCurve(const Curve &c) {
  if (!(c.pMax > c.pMin) || !(c.pMin >= 0.0f) || !(c.pMax <= 4.0f)) return false;
  if (!(c.k > 1.0f && c.k < 10000.0f) || !(c.beta > 1e-3f && c.beta < 1000.0f)) return false;
  for (int i = 0; i <= 10; ++i) {
    const double tau = tauRef(c, 0.1 + 2.2 * i / 10.0, 0.93);
    if (!(tau > 1.0 && tau < 100000.0)) return false;
  }
  return true;
}

// Vapor in the vented gas (docs/vent.md): the gas that leaves is saturated with
// the vapor of the liquid at its temperature, so only the fraction 1 - y of the
// counted moles is CO2. No parameter; y = (p_water + p_ethanol) / P_abs.
constexpr double WATER_ACTIVITY = 0.98;            // beer
constexpr double ETHANOL_ACTIVITY_COEFFICIENT = 5.0; // infinite dilution in water

// Saturation pressure of water, bar (Buck), liquid temperature in C.
inline double waterSaturationPressure(double tCelsius) {
  return 0.0061121 * exp((18.678 - tCelsius / 234.5) * (tCelsius / (257.14 + tCelsius)));
}

// Saturation pressure of ethanol, bar (Antoine, 1-78 C).
inline double ethanolSaturationPressure(double tCelsius) {
  return 0.00133322 * pow(10.0, 8.20417 - 1642.89 / (230.300 + tCelsius));
}

// Mole fraction of ethanol in the liquid from the ABV (% v/v): ethanol 0.789 g/mL
// (46.07 g/mol) in the rest of the volume taken as water (0.998 g/mL, 18.015 g/mol).
inline double ethanolMoleFraction(double abvPercent) {
  const double abv = fmin(fmax(abvPercent, 0.0), 30.0);
  const double ethanol = 0.789 * abv / 46.07;
  const double water = 0.998 * (100.0 - abv) / 18.015;
  return ethanol / (ethanol + water);
}

// Vapor fraction of the vented gas at the absolute pressure pAbs (bar, the mean
// pressure of the vent), 0 when the inputs are unusable.
inline double ventVaporFraction(double liquidCelsius, double abvPercent, double pAbs) {
  if (!isfinite(liquidCelsius) || liquidCelsius < -5.0 || liquidCelsius > 60.0 || !(pAbs > 0.1)) return 0.0;
  const double abv = isfinite(abvPercent) ? abvPercent : 0.0;
  const double vapor = WATER_ACTIVITY * waterSaturationPressure(liquidCelsius) +
      ethanolMoleFraction(abv) * ETHANOL_ACTIVITY_COEFFICIENT * ethanolSaturationPressure(liquidCelsius);
  return fmin(fmax(vapor / pAbs, 0.0), 0.5);
}

} // namespace VentModel
