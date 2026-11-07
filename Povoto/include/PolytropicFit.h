#pragma once
#include <math.h>
#include <stdint.h>

// Diagnostic polytropic exponent of a vent (docs/feedback.md, section 2). Pure functions;
// tests/polytropic_fit_bench.py is a line-by-line Python mirror: keep both in step.
// The pressure rise after the thermal settling is concave (CO2 exchange with the beer), so a
// line fitted to the end of a long interval and extrapolated back gives a settled pressure, and
// an exponent, that are too high. A parabola over a fixed window right after the settling only
// has to describe the pressure near x = 0.
namespace PolytropicFit {

constexpr uint8_t MAX_SAMPLES = 24;            // 30 s samples from 3 min: 3 to ~15 min
constexpr uint8_t MIN_SAMPLES = 12;            // 6 min of data; no line below it (mixing biases the median)
constexpr double FIRST_SAMPLE_MAX_MINUTES = 4; // after valve closing: a late start lengthens the extrapolation
constexpr double EXPONENT_MIN = 0.5;
constexpr double EXPONENT_MAX = 2.0;

struct Result {
  bool ok;
  double a;   // bar at x = 0 (settled pressure)
  double b;   // bar/min at x = 0
  double c;   // bar/min^2
  double rms; // bar, residuals inside the window
};

// Least squares P(x) = a + b x + c x^2, x in minutes. y is taken relative to the first sample so
// the residual sum keeps its precision.
inline Result fitParabola(const double *x, const double *y, uint8_t n) {
  Result r = {false, NAN, NAN, NAN, NAN};
  if (n < 3) return r;
  const double y0 = y[0];
  double s0 = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0, t0 = 0, t1 = 0, t2 = 0;
  for (uint8_t i = 0; i < n; ++i) {
    const double xi = x[i], xx = xi * xi, yi = y[i] - y0;
    s0 += 1; s1 += xi; s2 += xx; s3 += xx * xi; s4 += xx * xx;
    t0 += yi; t1 += xi * yi; t2 += xx * yi;
  }
  // Normal equations [s0 s1 s2; s1 s2 s3; s2 s3 s4] (a b c) = (t0 t1 t2), by Cramer's rule.
  const double det = s0 * (s2 * s4 - s3 * s3) - s1 * (s1 * s4 - s3 * s2) + s2 * (s1 * s3 - s2 * s2);
  if (!(fabs(det) > 1e-12)) return r;
  const double da = t0 * (s2 * s4 - s3 * s3) - s1 * (t1 * s4 - s3 * t2) + s2 * (t1 * s3 - s2 * t2);
  const double db = s0 * (t1 * s4 - s3 * t2) - t0 * (s1 * s4 - s3 * s2) + s2 * (s1 * t2 - t1 * s2);
  const double dc = s0 * (s2 * t2 - t1 * s3) - s1 * (s1 * t2 - t1 * s2) + t0 * (s1 * s3 - s2 * s2);
  const double a = da / det, b = db / det, c = dc / det;
  if (!isfinite(a) || !isfinite(b) || !isfinite(c)) return r;
  double ssr = 0;
  for (uint8_t i = 0; i < n; ++i) {
    const double e = (y[i] - y0) - (a + b * x[i] + c * x[i] * x[i]);
    ssr += e * e;
  }
  r.ok = true;
  r.a = a + y0;
  r.b = b;
  r.c = c;
  r.rms = sqrt(ssr / n);
  return r;
}

// n = ln(P_after / P_before) / ln(P_settled / P_before), absolute pressures; NAN when the
// pressures are out of order or n is outside EXPONENT_MIN..EXPONENT_MAX.
inline double exponent(double pBeforeAbs, double pAfterAbs, double pSettledAbs) {
  if (!(pAfterAbs > 0 && pSettledAbs > pAfterAbs && pBeforeAbs > pSettledAbs)) return NAN;
  const double n = log(pAfterAbs / pBeforeAbs) / log(pSettledAbs / pBeforeAbs);
  return isfinite(n) && n >= EXPONENT_MIN && n <= EXPONENT_MAX ? n : NAN;
}

} // namespace PolytropicFit
