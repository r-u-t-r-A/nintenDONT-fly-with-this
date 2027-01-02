#include "holes.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "eight.h"
#include "fft.h"
#include "resample.h"
#include "tables.h"

namespace hdz {

namespace {

constexpr int ROUNDS = 3;
constexpr float STEP = 0.4472136f, HALF = STEP / 2;  // 16QAM's levels: +-STEP and +-2 STEP
constexpr float CORNER = 0.7071068f;
constexpr int SHORT = 70;       // a piece of fewer samples does not show its place by the pilots alone: it waits for the cells
constexpr int TINY = 12;        // and this few are not worth it
constexpr float REACH = 14;     // samples a piece may be out of place. (Of two holes close together only the sum is known well)
constexpr int STEPS = 2;        // places a sample that are looked at first

struct Known {
  // by pilot phase and carrier from -444 on: 1 where a picture cell is; what the others carry, where that is known; 1 for the
  // centre's QPSK, the data link's and its neighbours'
  float cell[4][kBand] = {}, value[4][kBand] = {}, corner[kBand] = {};
  int pilots[4][kBand] = {}, n_pilots[4] = {};
  Known() {
    std::array<bool, kBand> pilot{};
    for (const int k : PILOTS) pilot[size_t(k + kEdge)] = true;
    for (int ph = 0; ph < 4; ph++)
      for (int j = 0; j < kBand; j++) {
        const int k = j - kEdge;
        const bool hole = k >= -8 && k <= 3, scattered = j % 8 == 0 && j / 8 % 4 == ph;
        if (hole) continue;
        if (pilot[size_t(j)] || scattered) value[ph][j] = kPilotSize * kPilotSign[size_t(j)], pilots[ph][n_pilots[ph]++] = j;
        else if (DATA_CELL[ph][table_bin(k)]) cell[ph][j] = 1;
        else corner[j] = 1;
      }
  }
};
const Known KNOWN;

// tanh, within 2 %, without a call so that the loops vectorise
inline float bend(float x) {
  x = std::min(3.0f, std::max(-3.0f, x));
  const float q = x * x;
  return x * (27 + q) / (27 + 9 * q);
}

struct Carriers {
  alignas(64) float re[kBand], im[kBand];
};
// carriers -444 ... 444 out of an FFT and into one
inline constexpr int FIRST = fft_bin(-kEdge), BELOW = N - FIRST;  // the first BELOW of them are at the FFT's end
inline void out_of(const float *f, float *band) { std::copy(f + FIRST, f + N, band), std::copy(f, f + kBand - BELOW, band + BELOW); }
inline void into(const float *band, float *f) {
  std::fill(f, f + N, 0.0f), std::copy(band, band + BELOW, f + FIRST), std::copy(band + BELOW, band + kBand, f);
}

struct Piece {
  int from, to;
  bool used;
  float at;           // it came so many samples late
  float cr, ci;       // and turned by this
  Carriers came;      // what it has in each carrier
};

// How alike a piece and the symbol x are when the piece is `at` samples late: sum of came conj(x) exp(i 2 pi f at / N) over the
// pilots, at n places from `at` on, `by` apart
void alike_pilots(const Piece &p, const Carriers &x, const int *pilots, int m, float at, float by, std::complex<float> *out, int n) {
  alignas(64) float ar[kBand], ai[kBand], cr[kBand], ci[kBand];
  for (int i = 0; i < m; i++) {
    const int j = pilots[i];
    const float a = p.came.re[j] * x.re[j] + p.came.im[j] * x.im[j], b = p.came.im[j] * x.re[j] - p.came.re[j] * x.im[j];
    const float w = float(2 * M_PI / N) * float(j - kEdge + 1), c = std::cos(w * at), s = std::sin(w * at);
    ar[i] = a * c - b * s, ai[i] = a * s + b * c, cr[i] = std::cos(w * by), ci[i] = std::sin(w * by);
  }
  for (int k = 0; k < n; k++) {
    float r = 0, q = 0;
    for (int i = 0; i < m; i++) {
      r += ar[i], q += ai[i];
      const float a = ar[i] * cr[i] - ai[i] * ci[i];
      ai[i] = ar[i] * ci[i] + ai[i] * cr[i], ar[i] = a;
    }
    out[k] = {r, q};
  }
}
// The same over all carriers, at three places next to each other
void alike3(const Piece &p, const Carriers &x, float at, float by, std::complex<float> (&out)[3]) {
  alignas(64) float cr[kBand], ci[kBand], ar[kBand], ai[kBand];
  ramp(cr, ci, kBand, double(at) * 2 * M_PI / N * (1 - kEdge), double(at) * 2 * M_PI / N);
  for (int j = 0; j < kBand; j++) {
    const float a = p.came.re[j] * x.re[j] + p.came.im[j] * x.im[j], b = p.came.im[j] * x.re[j] - p.came.re[j] * x.im[j];
    ar[j] = a * cr[j] - b * ci[j], ai[j] = a * ci[j] + b * cr[j];
  }
  ramp(cr, ci, kBand, double(by) * 2 * M_PI / N * (1 - kEdge), double(by) * 2 * M_PI / N);
  float r0 = 0, q0 = 0, rc = 0, qs = 0, rs = 0, qc = 0;
  for (int j = 0; j < kBand; j++) r0 += ar[j], q0 += ai[j], rc += ar[j] * cr[j], qs += ai[j] * ci[j], rs += ar[j] * ci[j], qc += ai[j] * cr[j];
  out[0] = {rc + qs, qc - rs}, out[1] = {r0, q0}, out[2] = {rc - qs, qc + rs};
}
// The top of the parabola through three sizes, in steps from the middle one
float top(float a, float b, float c) {
  const float d = a - 2 * b + c;
  return d < 0 ? std::clamp((a - c) / (2 * d), -1.0f, 1.0f) : a > c ? -1.0f : 1.0f;
}
void turn(Piece &p, std::complex<float> c) {
  const float m = std::abs(c) + 1e-30f;
  p.cr = c.real() / m, p.ci = c.imag() / m;
}

}  // namespace

bool fill_holes(const HoleSymbol &s, int ph, const Gains &g, float noise, std::complex<float> *out) {
  alignas(64) float wr[N], wi[N], xr[N], xi[N], yr[N], yi[N], tr[N], ti[N];
  // the samples, the carrier out of them
  ramp(tr, ti, N, s.phase, s.step);
  for (int i = 0; i < N; i += 8) {
    const auto [r0, r1] = from_halves(load8w(s.re + i));
    const auto [i0, i1] = from_halves(load8w(s.im + i));
    const f4 c0 = load4(tr + i), c1 = load4(tr + i + 4), s0 = load4(ti + i), s1 = load4(ti + i + 4);
    store4(wr + i, r0 * c0 - i0 * s0), store4(wr + i + 4, r1 * c1 - i1 * s1), store4(wi + i, r0 * s0 + i0 * c0), store4(wi + i + 4, r1 * s1 + i1 * c1);
  }
  // its pieces, each to its carriers
  Piece piece[HoleSymbol::MOST + 1];
  int n = 0;
  for (int h = 0, from = 0; h <= s.n; from = h < s.n ? s.at[h].to : N, h++) {
    const int to = h < s.n ? s.at[h].from : N;
    if (to - from < TINY) continue;
    Piece &p = piece[n++];
    p = Piece{from, to, false, 0, 1, 0, {}};
    std::fill(xr, xr + N, 0.0f), std::fill(xi, xi + N, 0.0f);
    std::copy(wr + from, wr + to, xr + from), std::copy(wi + from, wi + to, xi + from);
    fft1024(xr, xi, yr, yi);
    out_of(yr, p.came.re), out_of(yi, p.came.im);
  }
  // the channel: what a cell of 1 comes as, before the carriers' turn
  alignas(64) float cr[kBand], ci[kBand];
  Carriers ch, d = {}, x;
  ramp(cr, ci, kBand, s.a, s.b);
  for (int j = 0; j < kBand; j++) {
    const float q = 1 / (g.re[j] * g.re[j] + g.im[j] * g.im[j] + 1e-30f), r = g.re[j] * q, i = -g.im[j] * q;
    ch.re[j] = r * cr[j] + i * ci[j], ch.im[j] = i * cr[j] - r * ci[j];
  }
  const float *const cell = KNOWN.cell[ph], *const value = KNOWN.value[ph], *const corner = KNOWN.corner;
  const auto as_sent = [&] {
    for (int j = 0; j < kBand; j++) x.re[j] = d.re[j] * ch.re[j] - d.im[j] * ch.im[j], x.im[j] = d.re[j] * ch.im[j] + d.im[j] * ch.re[j];
  };
  // where each piece is, by the pilots
  std::copy(value, value + kBand, d.re), as_sent();
  const int *const pilots = KNOWN.pilots[ph];
  int used = 0;
  for (int i = 0; i < n; i++) {
    Piece &p = piece[i];
    const bool placed = s.placed && p.from == 0;
    if (!placed && p.to - p.from < SHORT) continue;
    if (!placed) {
      constexpr int M = int(REACH) * STEPS;
      std::complex<float> c[2 * M + 1];
      float size[2 * M + 1];
      alike_pilots(p, x, pilots, KNOWN.n_pilots[ph], -REACH, 1.0f / STEPS, c, 2 * M + 1);
      for (int k = 0; k <= 2 * M; k++) size[k] = std::abs(c[k]);
      const int best = int(std::max_element(size, size + 2 * M + 1) - size);
      p.at = float(best - M) / STEPS + (best > 0 && best < 2 * M ? top(size[best - 1], size[best], size[best + 1]) / STEPS : 0);
    }
    if (std::complex<float> c; p.to - p.from >= SHORT) alike_pilots(p, x, pilots, KNOWN.n_pilots[ph], p.at, 0, &c, 1), turn(p, c);
    p.used = true, used += p.to - p.from;
  }
  if (used < N / 2) return false;

  // v: the error of a coordinate that the cells are decided with: the noise, and what the missing samples add, as much as is
  // not known yet of what they were
  float v = 0, own = 1;
  Carriers z{};
  for (int r = 0; r <= ROUNDS; r++) {
    // what came, each piece put in its place, and where nothing came what the cells say: x + came - (x where something came).
    // A piece cut out of x late and put back in place is x cut that much earlier, so one way there and back does for all
    if (r) as_sent();
    Carriers sum = {};
    alignas(64) float came[N];
    std::fill(came, came + N, 0.0f);
    for (int i = 0; i < n; i++) {
      Piece &p = piece[i];
      if (r >= 1) {  // its place again, by all carriers
        std::complex<float> c[3];
        if (!p.used) {
          if (r < 2) continue;
          float best = -1, at = 0;
          for (float k = 0.5f - REACH; k < REACH; k += 1.5f) {
            alike3(p, x, k, 0.5f, c);
            for (int m = 0; m < 3; m++)
              if (const float size = std::abs(c[m]); size > best) best = size, at = k + float(m - 1) * 0.5f;
          }
          p.at = at, p.used = true, used += p.to - p.from;
        }
        const float by = r == 1 ? 0.25f : 0.1f;
        alike3(p, x, p.at, by, c);
        const float t = top(std::abs(c[0]), std::abs(c[1]), std::abs(c[2]));
        p.at += by * t, turn(p, c[1] + t / 2 * (c[2] - c[0]) + t * t / 2 * (c[0] - 2.0f * c[1] + c[2]));
      }
      const double w = double(p.at) * 2 * M_PI / N;
      ramp(cr, ci, kBand, w * (1 - kEdge), w);
      for (int j = 0; j < kBand; j++) {
        const float a = p.came.re[j] * p.cr + p.came.im[j] * p.ci, b = p.came.im[j] * p.cr - p.came.re[j] * p.ci;
        sum.re[j] += a * cr[j] - b * ci[j], sum.im[j] += a * ci[j] + b * cr[j];
      }
      // (an edge between two samples counts as its part of the one it is in; the symbol goes round)
      const float from = float(p.from) - p.at, to = float(p.to) - p.at;
      for (int k = int(std::floor(from)); k < int(std::ceil(to)); k++) came[k & (N - 1)] += std::min(1.0f, std::min(float(k + 1) - from, to - float(k)));
    }
    if (r) {
      into(x.re, xi), into(x.im, xr);  // (changed over: back to samples, and so after)
      fft1024(xr, xi, yr, yi);
      for (int k = 0; k < N; k++) {
        const float m = (1 - came[k]) * (1.0f / N);
        xr[k] = yi[k] * m, xi[k] = yr[k] * m;
      }
      fft1024(xr, xi, yr, yi);
      Carriers y;
      out_of(yr, y.re), out_of(yi, y.im);
      for (int j = 0; j < kBand; j++) sum.re[j] += y.re[j], sum.im[j] += y.im[j];
    }
    // as cells, without what of them only their own last guess said
    const float share = 1 - float(used) / N, back = 1 / (1 - share);
    own = r ? share : 0;
    for (int j = 0; j < kBand; j++) {
      const float q = 1 / (ch.re[j] * ch.re[j] + ch.im[j] * ch.im[j] + 1e-30f), a = (sum.re[j] * ch.re[j] + sum.im[j] * ch.im[j]) * q, b = (sum.im[j] * ch.re[j] - sum.re[j] * ch.im[j]) * q;
      z.re[j] = (a - own * d.re[j]) * back, z.im[j] = (b - own * d.im[j]) * back;
    }
    if (r == ROUNDS) break;
    if (!r) v = (noise + share * back + 0.02f) / 2;
    const float u = HALF / v;
    float open = 0;
    for (int j = 0; j < kBand; j++) {
      // between the levels -2, -1, 1, 2 (x STEP): half a step, a whole one and half a step up
      const float r1 = bend(u * (z.re[j] + 1.5f * STEP)), r2 = bend(2 * u * z.re[j]), r3 = bend(u * (z.re[j] - 1.5f * STEP));
      const float i1 = bend(u * (z.im[j] + 1.5f * STEP)), i2 = bend(2 * u * z.im[j]), i3 = bend(u * (z.im[j] - 1.5f * STEP));
      const float er = HALF * (r1 + r3) + STEP * r2, ei = HALF * (i1 + i3) + STEP * i2;
      open += cell[j] * (HALF * HALF * (4 - r1 * r1 - r3 * r3 - i1 * i1 - i3 * i3) + STEP * STEP * (2 - r2 * r2 - i2 * i2));
      const float kr = corner[j] * CORNER * bend(CORNER / v * z.re[j]), ki = corner[j] * CORNER * bend(CORNER / v * z.im[j]);
      d.re[j] = cell[j] * er + value[j] + kr, d.im[j] = cell[j] * ei + ki;
    }
    v = (noise + share * back * open / kBand + (r ? 0 : 0.005f)) / 2;
  }
  // back to the band as the other symbols have it: a cell times its channel, with the carriers' turn
  float *const o = reinterpret_cast<float *>(out);
  for (int j = 0; j < kBand; j++) {
    const float q = 1 / (g.re[j] * g.re[j] + g.im[j] * g.im[j] + 1e-30f), r = g.re[j] * q, i = -g.im[j] * q;
    o[2 * j] = z.re[j] * r - z.im[j] * i, o[2 * j + 1] = z.re[j] * i + z.im[j] * r;
  }
  return true;
}

}  // namespace hdz
