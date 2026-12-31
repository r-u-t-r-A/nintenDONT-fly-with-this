#include "direct.h"
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstring>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
#include <cstdio>
#include <cstdlib>
namespace {
inline float fatan2(float y, float x) {          // as in stitch.cpp
  const float ax = std::fabs(x), ay = std::fabs(y), mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax, a = mn / (mx + 1e-9f), s = a * a;
  float r = ((((-0.0117719f * s + 0.0531341f) * s - 0.1329879f) * s + 0.1980f) * s - 0.3332396f) * s * a + a;
  r = ay > ax ? 1.57079637f - r : r; r = x < 0 ? 3.14159274f - r : r; return y < 0 ? -r : r;
}
constexpr int LT = 32, CT = 48, PH = 64;           // taps for brightness and colour, steps between two samples
constexpr int kTop = 18;                          // the first line shown, counted from the vertical sync's
constexpr double kStart = 9.04, kWidth = 53.33;      // us after the sync edge, and how much of a line is shown
struct Taps { float l[PH + 1][LT], c[PH + 1][CT]; double fs = 0; };
void low_pass(float *h, int n, double frac, double cut, double fs, double notch) {
  double v[64], s = 0; const double f = 2 * cut / fs;
  for (int k = 0; k < n; k++) { const double u = k - (n / 2 - 1) - frac, q = M_PI * f * u, w = u / (n / 2); v[k] = (std::abs(q) < 1e-9 ? 1 : std::sin(q) / q) * (std::abs(w) >= 1 ? 0 : .54 + .46 * std::cos(M_PI * w)); s += v[k]; }
  if (notch > 0) {        // nothing at the colour carrier: take its share out, in the same window
    const double o = 2 * M_PI * notch / fs; double cc = 0, ss = 0, wc = 0; std::vector<double> win(n);
    for (int k = 0; k < n; k++) { const double u = k - (n / 2 - 1) - frac, w = u / (n / 2); win[k] = std::abs(w) >= 1 ? 0 : .54 + .46 * std::cos(M_PI * w); cc += v[k] * std::cos(o * u); ss += v[k] * std::sin(o * u); wc += win[k] / 2; }
    for (int k = 0; k < n; k++) { const double u = k - (n / 2 - 1) - frac; v[k] -= win[k] * (cc * std::cos(o * u) + ss * std::sin(o * u)) / wc; }
    s = 0; for (int k = 0; k < n; k++) s += v[k];
  }
  for (int k = 0; k < n; k++) h[k] = float(v[k] / s);
}
const Taps &taps(double fs) {        // one set per tuning: the rate only changes with it
  static std::mutex m; static std::vector<Taps *> all; std::lock_guard<std::mutex> l(m); for (auto *t : all) if (std::abs(t->fs - fs) < .02) return *t;
  auto *t = new Taps; t->fs = fs; for (int p = 0; p <= PH; p++) { low_pass(t->l[p], LT, double(p) / PH, 3.1, fs, 3.579545); low_pass(t->c[p], CT, double(p) / PH, 0.9, fs, 0); } all.push_back(t); return *t;
}
inline float sum(const float *d, int n) {
  float s = 0; int i = 0;
#ifdef __ARM_NEON
  float32x4_t a = vdupq_n_f32(0), b = a; for (; i + 8 <= n; i += 8) { a = vaddq_f32(a, vld1q_f32(d + i)); b = vaddq_f32(b, vld1q_f32(d + i + 4)); } s = vaddvq_f32(vaddq_f32(a, b));
#endif
  for (; i < n; i++) s += d[i];
  return s;
}
// FM of n samples (a multiple of 8): d[i] = MHz between samples i and i + 1, less shift. What the receiver's centre notch took away is put
// back on the way, as restore_centre() does it. One pass over eight parts side by side: that loop waits for its own results most of the
// time, and the demodulator fits into the waits.
void demodulate(const cf *x, int n, double fs, float shift, float *d) {
  const float G = float(fs / 2 / M_PI);
#ifdef __ARM_NEON
  const Centre c = centre_of(x, size_t(n), fs); const int m = n / 8, UP = std::min(384, m); const ptrdiff_t M = 2 * m; const float *s = reinterpret_cast<const float *>(x);
  const float32x4_t w = vdupq_n_f32(1 + .5f * c.p), P = vdupq_n_f32(c.p), RR = vdupq_n_f32(c.R), one = vdupq_n_f32(1), neg = vdupq_n_f32(-1), tiny = vdupq_n_f32(1e-3f), kk = vdupq_n_f32(c.k);
  const float32x4_t g = vdupq_n_f32(G), sh = vdupq_n_f32(shift), pi = vdupq_n_f32(3.14159274f), hp = vdupq_n_f32(1.57079637f), eps = vdupq_n_f32(1e-9f);
  const float32x4_t c5 = vdupq_n_f32(-0.0117719f), c4 = vdupq_n_f32(0.0531341f), c3 = vdupq_n_f32(-0.1329879f), c2 = vdupq_n_f32(0.1980f), c1 = vdupq_n_f32(-0.3332396f);
  struct St { float32x4_t mr, mi, r, i; } A{vdupq_n_f32(0), vdupq_n_f32(0), vdupq_n_f32(0), vdupq_n_f32(0)}, B = A;
  auto step = [&](float32x4_t u0, float32x4_t u1, St &t) __attribute__((always_inline)) {       // the next sample of four parts; gives the turn since the last
    const float32x4_t yr = vuzp1q_f32(u0, u1), yi = vuzp2q_f32(u0, u1), r = vfmaq_f32(t.mr, yr, w), i = vfmaq_f32(t.mi, yi, w), z = vfmaq_f32(vfmaq_f32(tiny, r, r), i, i);
    float32x4_t e = vrsqrteq_f32(z); e = vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(z, e), e));
    const float32x4_t q = vmulq_f32(kk, vmaxq_f32(neg, vminq_f32(one, vsubq_f32(vmulq_f32(RR, e), one)))); t.mr = vfmaq_f32(vfmaq_f32(t.mr, P, yr), q, r); t.mi = vfmaq_f32(vfmaq_f32(t.mi, P, yi), q, i);
    const float32x4_t re = vfmaq_f32(vmulq_f32(r, t.r), i, t.i), im = vfmsq_f32(vmulq_f32(i, t.r), r, t.i); t.r = r; t.i = i; return float32x4x2_t{{re, im}}; };
  auto angle = [&](float32x4x2_t v) __attribute__((always_inline)) {
    const float32x4_t ax = vabsq_f32(v.val[0]), ay = vabsq_f32(v.val[1]), mx = vaddq_f32(vmaxq_f32(ax, ay), eps), mn = vminq_f32(ax, ay); float32x4_t rc = vrecpeq_f32(mx); rc = vmulq_f32(rc, vrecpsq_f32(mx, rc)); rc = vmulq_f32(rc, vrecpsq_f32(mx, rc));
    const float32x4_t a = vmulq_f32(mn, rc), q = vmulq_f32(a, a); float32x4_t r = vfmaq_f32(c4, c5, q); r = vfmaq_f32(c3, r, q); r = vfmaq_f32(c2, r, q); r = vfmaq_f32(c1, r, q); r = vfmaq_f32(a, vmulq_f32(r, q), a);
    r = vbslq_f32(vcgtq_f32(ay, ax), vsubq_f32(hp, r), r); r = vbslq_f32(vcltzq_f32(v.val[0]), vsubq_f32(pi, r), r); r = vbslq_f32(vcltzq_f32(v.val[1]), vnegq_f32(r), r); return vsubq_f32(vmulq_f32(r, g), sh); };
  for (int j = -UP; j <= 0; j++) {                // a run-up into the part before; the first part has none
    if (j == 0) for (auto *v : {&A.mr, &A.mi}) *v = vsetq_lane_f32(0, *v, 0);
    const float *q = s + 2 * j, *q0 = j < 0 ? s : q;
    const auto a = step(vcombine_f32(vld1_f32(q0), vld1_f32(q + M)), vcombine_f32(vld1_f32(q + 2 * M), vld1_f32(q + 3 * M)), A), b = step(vcombine_f32(vld1_f32(q + 4 * M), vld1_f32(q + 5 * M)), vcombine_f32(vld1_f32(q + 6 * M), vld1_f32(q + 7 * M)), B);
    if (j == 0) { float o[8]; vst1q_f32(o, angle(a)); vst1q_f32(o + 4, angle(b)); for (int l = 1; l < 8; l++) d[l * m - 1] = o[l]; }
  }
  for (int j = 1; j < m; j++) {
    const float *q = s + 2 * j; float *o = d + j - 1;
    const float32x4_t a = angle(step(vcombine_f32(vld1_f32(q), vld1_f32(q + M)), vcombine_f32(vld1_f32(q + 2 * M), vld1_f32(q + 3 * M)), A)), b = angle(step(vcombine_f32(vld1_f32(q + 4 * M), vld1_f32(q + 5 * M)), vcombine_f32(vld1_f32(q + 6 * M), vld1_f32(q + 7 * M)), B));
    vst1q_lane_f32(o, a, 0); vst1q_lane_f32(o + m, a, 1); vst1q_lane_f32(o + 2 * m, a, 2); vst1q_lane_f32(o + 3 * m, a, 3); vst1q_lane_f32(o + 4 * m, b, 0); vst1q_lane_f32(o + 5 * m, b, 1); vst1q_lane_f32(o + 6 * m, b, 2); vst1q_lane_f32(o + 7 * m, b, 3);
  }
#else
  static thread_local std::vector<cf> y; y.assign(x, x + n); restore_centre(y, fs);
  for (int i = 0; i + 1 < n; i++) { const cf v = y[size_t(i) + 1] * std::conj(y[size_t(i)]); d[i] = fatan2(v.imag(), v.real()) * G - shift; }
#endif
}
// Four sums side by side: one would wait for its last addition each time. N: a multiple of 16.
template <int N> inline float dot(const float *h, const float *q) {
#ifdef __ARM_NEON
  float32x4_t a = vmulq_f32(vld1q_f32(h), vld1q_f32(q)), b = vmulq_f32(vld1q_f32(h + 4), vld1q_f32(q + 4)), c = vmulq_f32(vld1q_f32(h + 8), vld1q_f32(q + 8)), d = vmulq_f32(vld1q_f32(h + 12), vld1q_f32(q + 12));
  for (int i = 16; i < N; i += 16) { a = vfmaq_f32(a, vld1q_f32(h + i), vld1q_f32(q + i)); b = vfmaq_f32(b, vld1q_f32(h + i + 4), vld1q_f32(q + i + 4)); c = vfmaq_f32(c, vld1q_f32(h + i + 8), vld1q_f32(q + i + 8)); d = vfmaq_f32(d, vld1q_f32(h + i + 12), vld1q_f32(q + i + 12)); }
  return vaddvq_f32(vaddq_f32(vaddq_f32(a, b), vaddq_f32(c, d)));
#else
  float v = 0; for (int i = 0; i < N; i++) v += h[i] * q[i]; return v;
#endif
}
inline float median(std::vector<float> &v) { auto q = v.begin() + v.size() / 2; std::nth_element(v.begin(), q, v.end()); return *q; }
}  // namespace

void Direct::reset() { flow.reset(); std::lock_guard<std::mutex> l(_m); std::fill(_t.begin(), _t.end(), -1e18); std::fill(_px.begin(), _px.end(), 0xff000000u); top = -1; _votes[0] = _votes[1] = _votes[2] = _votes[3] = -1; _tip = _blank = 0; }

bool Direct::measure(const Piece &p, double fs, double shift, const Stitcher::Clock &k, Work &w, Sync &s) const {
  const int n = w.n = (int(p.x.size()) & ~7) - 1; if (n < 1400) return false; const bool few = n < 9000;             // some lines only: the lock's own period serves better
  w.d.resize(size_t(n) + 64); demodulate(p.x.data(), n + 1, fs, float(shift), w.d.data()); const float *d = w.d.data(); std::fill(w.d.begin() + n, w.d.end(), 0.f);
  auto mean = [&](double a, double b) { const int i = std::clamp(int(a), 0, n - 1), j = std::clamp(int(b), i + 1, n); return sum(d + i, j - i) / float(j - i); };
  const double per = k.P * fs; double first = (k.T0 + std::ceil((p.t - k.T0) / k.P) * k.P - p.t) * fs; std::vector<float> tip, bla, e; std::vector<double> at;
  if (k.wide) {                    // where 4 us of every line are lowest, up to 8 us around: nothing in a picture lies under the sync
    double best = -1e9, at_ = 0; const double reach = k.lost ? k.P / 2 : 8; for (double o = -reach; o <= reach; o += .4) { double v = 0; int c = 0; for (double a = first + o * fs + (o < 0 ? per : 0); a + 8 * fs < n; a += per, c++) v -= mean(a + .35 * fs, a + 4.35 * fs); if (c && v / c > best) best = v / c, at_ = o; }
    first += at_ * fs; if (first < 0) first += per;
  }
  for (double a = first; a + 8 * fs < n; a += per) { tip.push_back(mean(a + .6 * fs, a + 4.1 * fs)); bla.push_back(mean(a + 5.5 * fs, a + 7.5 * fs)); at.push_back(a); }
  if (at.size() < (k.lost ? 8 : k.wide ? 4 : 1)) return false;
  std::vector<float> q = tip; const float tm = median(q); q = bla; const float bm = median(q); if (bm - tm < .35f) return false; const float mid = (tm + bm) / 2;
  const int R = int(1.6 * fs); std::vector<double> kx, ke;
  for (size_t j = 0; j < at.size(); j++) { const int c = int(at[j]); double z = 1e9; float was = mean(c - R - 3, c - R + 4);
    for (int i = std::max(4, c - R) + 1; i < std::min(n - 4, c + R); i++) { const float y = (d[i - 3] + d[i - 2] + d[i - 1] + d[i] + d[i + 1] + d[i + 2] + d[i + 3]) / 7; if (was > mid && y <= mid) { const double v = i - 1 + (was - mid) / (was - y) - at[j]; if (std::abs(v) < std::abs(z)) z = v; } was = y; }
    if (z < 1e8) { kx.push_back(double(j)); ke.push_back(z); } }
  if (ke.size() < (few ? 1 : 4) || ke.size() * 2 < at.size()) return false;
  q.assign(ke.begin(), ke.end()); const float med = median(q); double sx = 0, sy = 0, sxx = 0, sxy = 0, c = 0;
  for (size_t j = 0; j < ke.size(); j++) if (std::abs(ke[j] - med) < 6) { sx += kx[j]; sy += ke[j]; sxx += kx[j] * kx[j]; sxy += kx[j] * ke[j]; c++; }
  if (c < (few ? 1 : 4) || c * 2 < double(at.size())) return false;
  const double sl = few ? 0 : std::clamp((c * sxy - sx * sy) / std::max(1e-9, c * sxx - sx * sx), -3., 3.), b0 = (sy - sl * sx) / c;
  w.a0 = first + b0 + 1.5; w.per = per + sl; w.tip = tm; w.blank = bm;
  // The lock takes the middle line's time: the steadiest.
  const double mj = std::floor(sx / c + .5); s.ok = true; s.pal = false; s.at_us = (w.a0 + mj * w.per) / fs; s.period_us = w.per / fs; s.tip = tm; s.blank = bm; s.depth = bm - tm; return true;
}

// The vertical sync: lines at the sync level for most of both halves. It starts with a line in one field, half a line in in the other.
void Direct::vote(int v) { std::lock_guard<std::mutex> l(_m); _votes[_nv++ & 3] = v; int c = 0; for (int q : _votes) c += q == v; if (c >= 2) top = v, search = false; }
void Direct::check(bool unknown) { std::lock_guard<std::mutex> l(_m); for (int &q : _votes) q = -1; if (unknown) top = -1; search = true; _odd = 0; }

void Direct::draw(const Piece &p, double fs, const Stitcher::Clock &k, Work &w) {
  const int n = w.n, L = 525; const float *d = w.d.data(); const Taps &T = taps(fs);
  const float t0 = _tip, b0 = _blank; const float tip = t0 == 0 && b0 == 0 ? w.tip : t0 + .05f * (w.tip - t0), bla = t0 == 0 && b0 == 0 ? w.blank : b0 + .05f * (w.blank - b0); _tip = tip; _blank = bla;
  const float dep = std::max(.3f, bla - tip), mid = (tip + bla) / 2;
  auto mean = [&](double a, double b) { const int i = std::clamp(int(a), 0, n - 1), j = std::clamp(int(b), i + 1, n); return sum(d + i, j - i) / float(j - i); };
  const int64_t kl = llround((p.t + w.a0 / fs - k.T0) / k.P); const int nl = int((n - w.a0) / w.per) + 1;
  // broad pulses
  { uint32_t A = 0, B = 0, V = 0; for (int j = 0; j < nl && j < 32; j++) { const double a = w.a0 + j * w.per; if (a + .5 * w.per + 26 * fs > n) break; V |= 1u << j; auto low = [&](double u) { return mean(a + u * fs, a + (u + 6) * fs) < mid && mean(a + (u + 6) * fs, a + (u + 12) * fs) < mid && mean(a + (u + 12) * fs, a + (u + 18) * fs) < mid; }; A |= uint32_t(low(7)) << j; B |= uint32_t(low(k.P / 2 + 6)) << j; }
    for (int j = 1; j < 31; j++) { const uint32_t was = 1u << (j - 1), is = 1u << j, nx = 2u << j; if (!(V & was) || !(V & is) || !(V & nx)) continue; const int s = int(((k.N0 + kl + j) % L + L) % L);
      if (!(A & was) && !(B & was) && (A & is) && (B & is) && (A & nx) && (B & nx)) vote(s);
      else if (!(A & was) && !(B & was) && !(A & is) && (B & is) && (A & nx) && (B & nx)) vote((s + L - 262) % L); } }
  const int v0 = top; newest = std::max(newest.load(), p.t); if (v0 < 0) return;
  // The colour carrier runs through all lines of a piece: 227.5 turns a line. The bursts together give its phase.
  const double om = 2 * M_PI * 227.5 / w.per; bool col = colour; double br = 0, bi = 0, bn = 0; const int span = int(w.per) + 80;
  w.cs.resize(size_t(span)); w.sn.resize(size_t(span)); w.mr.resize(size_t(span)); w.mi.resize(size_t(span));
  { std::complex<double> o = 1, st = std::polar(1., om); for (int i = 0; i < span; i++) { if (i % 256 == 0) o = std::polar(1., om * i); w.cs[size_t(i)] = float(o.real()); w.sn[size_t(i)] = float(o.imag()); o *= st; } }
  if (col) { for (int j = 0; j < nl; j++) { const double a = w.a0 + j * w.per; const int i0 = int(a + 5.7 * fs), m = int(1.6 * fs); if (i0 + m >= n) break; const float dc = mean(i0, i0 + m); float r = 0, i = 0; for (int q = 0; q < m; q++) { const float v = d[i0 + q] - dc; r += v * w.cs[size_t(q)]; i -= v * w.sn[size_t(q)]; }
      const std::complex<double> z = std::complex<double>(r, i) * std::polar(1. / m, -std::fmod(om * i0, 2 * M_PI)); const double q = std::abs(z); if (q > .5 * dep) continue; br += z.real(); bi += z.imag(); bn += q; }
    const double q = std::hypot(br, bi); const float co = bn > 0 ? float(q / bn) : 0.f; burst = burst + .1f * (co - burst); if (co < .7f || q / nl < .02 * dep) col = false; }
  const double bm = std::hypot(br, bi) / std::max(1, nl), bp = std::atan2(bi, br); const float kuv = float(.215 / std::max(1e-3, bm)); const float ys = 1.f / (2.5f * dep);
  static thread_local std::vector<uint32_t> row(W); static thread_local std::vector<float> U(W / 4 + 2), V(W / 4 + 2);
  int cnt = 0; double begin = 0; bool lastl = false;
  for (int j = w.a0 - w.per + 5.5 * fs >= 0 ? -1 : 0; j < nl; j++) {       // the first line may lack its sync: breaks are put there
    const double a = w.a0 + j * w.per; if (a + (kStart + kWidth) * fs + CT / 2 + 2 > n) continue;
    const int s = int(((k.N0 + kl + j) % L + L) % L), r = (s - v0 + L) % L; int y;            // 0: the line the vertical sync starts with
    if (r >= kTop && r < kTop + H / 2) y = 2 * (r - kTop); else if (r >= kTop + 263 && r < kTop + 263 + H / 2) y = 2 * (r - kTop - 263) + 1; else continue;
    const float lb = mean(a + 5.5 * fs, a + 7.5 * fs), dc = std::abs(lb - bla) < .5f * dep ? .5f * (lb + bla) : bla;
    const double sx = a + kStart * fs - .5, st = kWidth * fs / W;
    if (col) {
      const int i0 = std::max(0, int(sx) - CT); const int m = std::min({span, n - i0, int(kWidth * fs) + 2 * CT + 4}); const float *q = d + i0; float *mr = w.mr.data(), *mi = w.mi.data(); const float *cs = w.cs.data(), *sn = w.sn.data();
      for (int i = 0; i < m; i++) { const float v = q[i] - dc; mr[i] = v * cs[i]; mi[i] = -v * sn[i]; }
      const double th = -std::fmod(om * i0, 2 * M_PI) - bp; const float rr = float(std::cos(th)) * kuv, ri = float(std::sin(th)) * kuv;
      for (int g = 0; g <= W / 4; g++) { const double at = sx + 4 * g * st - i0; const int b = int(at); const float *h = T.c[int((at - b) * PH + .5)], *zr = mr + b - (CT / 2 - 1), *zi = mi + b - (CT / 2 - 1); if (b + CT / 2 + 1 > m) { U[size_t(g)] = V[size_t(g)] = 0; continue; } const float re = dot<CT>(h, zr), im = dot<CT>(h, zi); U[size_t(g)] = -(re * rr - im * ri); V[size_t(g)] = -(re * ri + im * rr); }
    }
    float Y[W], R[W], G[W], B[W];
    for (int i = 0; i < W; i++) { const double at = sx + i * st; const int b = int(at); const float *h = T.l[int((at - b) * PH + .5)], *q = d + b - (LT / 2 - 1); const float v = dot<LT>(h, q); Y[i] = (v - dc) * ys * 255.f; }
    if (col) { float u[W], v[W]; for (int g = 0; g < W / 4; g++) { const float a0 = U[size_t(g)] * 255.f, da = U[size_t(g) + 1] * 255.f - a0, c0 = V[size_t(g)] * 255.f, dc2 = V[size_t(g) + 1] * 255.f - c0; for (int q = 0; q < 4; q++) { u[4 * g + q] = a0 + da * .25f * float(q); v[4 * g + q] = c0 + dc2 * .25f * float(q); } }
      for (int i = 0; i < W; i++) { R[i] = Y[i] + 1.140f * v[i]; G[i] = Y[i] - .395f * u[i] - .581f * v[i]; B[i] = Y[i] + 2.032f * u[i]; } }
    else for (int i = 0; i < W; i++) R[i] = G[i] = B[i] = Y[i];
    for (int i = 0; i < W; i++) { auto c8 = [](float v) { v = v < 0 ? 0 : v; v = v > 255.f ? 255.f : v; return uint32_t(int(v)); }; row[size_t(i)] = c8(R[i]) | c8(G[i]) << 8 | c8(B[i]) << 16 | 0xff000000u; }
    memcpy(&_px[size_t(y) * W], row.data(), W * 4); { const bool nw = std::abs(p.t - _t[size_t(y)]) > 6000; fresh += nw; got += nw; by_row[y] += nw; } _t[size_t(y)] = p.t; drawn++; { const int q = y >> 1; const double b = p.t + a / fs - q * k.P; if (cnt && std::abs(b - begin) > 4000) { drew(begin, cnt, lastl); cnt = 0; lastl = false; } cnt++; begin = b; lastl |= q >= H / 2 - 4; }
    if (static const char *df = getenv("SWRX_ROWS"); df) {        // for the bench: 12 s of rows with their times, kept in memory, then written
      static std::mutex m; static std::vector<uint8_t> b; static double t0 = 0; static bool over = false; std::lock_guard<std::mutex> l(m); const double t = p.t + a / fs; if (!t0) { if (flow.speed < 6) goto shown; t0 = t; b.reserve(size_t(300) << 20); }     // from when the camera moves
      if (!over && t - t0 < 12e6) { const size_t o = b.size(); b.resize(o + 12 + W * 3); const int32_t yy = y; memcpy(&b[o], &t, 8); memcpy(&b[o + 8], &yy, 4); for (int i = 0; i < W; i++) memcpy(&b[o + 12 + size_t(i) * 3], &row[size_t(i)], 3); }
      else if (!over) { over = true; FILE *f = fopen(df, "wb"); if (f) { fwrite(b.data(), 1, b.size(), f); fclose(f); } fprintf(stderr, "rows written\n"); std::vector<uint8_t>().swap(b); } }
    shown:
    const int o = y ^ 1; if (fast) { memcpy(&_px[size_t(o) * W], row.data(), W * 4); _t[size_t(o)] = p.t; if (mend) flow.put(y, p.t + a / fs, row.data()); }
  }
  if (cnt) drew(begin, cnt, lastl);
}
void Direct::drew(double begin, int lines, bool last) {
  std::lock_guard<std::mutex> l(_fm); Field *f = nullptr, *old = _f; for (auto &q : _f) { if (std::abs(q.t - begin) < 4000) f = &q; if (q.t < old->t) old = &q; }
  if (!f) { if (begin < old->t) return; f = old; *f = Field{}; f->t = begin; }
  f->n += lines; f->last |= last; f->at = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); if (f->last) _fcv.notify_all();
}
bool Direct::wait_field(double ms, double *begin) {
  auto now = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  std::unique_lock<std::mutex> l(_fm); const double end = now() + ms;
  for (;;) {
    double nap = end - now(); if (nap <= 0) return false;
    for (auto &q : _f) if (q.last && !q.out) {              // its last piece is drawn; an earlier one may still be on another core
      const double more = q.at + 3 - now(); if (q.n < H / 2 - 4 && more > 0) { nap = std::min(nap, more); continue; }
      q.out = true; bool newer = false; for (auto &z : _f) newer |= z.out && z.t > q.t; if (newer) continue; *begin = q.t; return true; }
    _fcv.wait_for(l, std::chrono::duration<double, std::milli>(std::max(.2, nap)));
  }
}
// The pair of rows a line of the frame draws, or -1.
static int pair_of(int64_t line, int v0) { const int r = int(((line - v0) % 525 + 525) % 525); return r >= kTop && r < kTop + 240 ? r - kTop : r >= kTop + 263 && r < kTop + 503 ? r - kTop - 263 : -1; }
constexpr double kBefore = 1.5, kAfter = 65.5;       // us a piece needs before a line's sync edge and after it for the line to be drawn
double Direct::plan(const Stitcher::Clock &k, double t_min, double us) const {
  const int v0 = top; if (!k.ok || v0 < 0) return -1; const int n = int((us - kBefore - kAfter) / k.P) + 1; if (n < 1) return -1;
  const int64_t l0 = int64_t(std::ceil((t_min + kBefore - k.T0) / k.P)); double bv = -1; int bj = 0;
  auto worth = [&](int64_t l) { const int g = pair_of(k.N0 + l, v0); if (g < 0) return 0.; const double a = std::clamp((t_min - _due[size_t(g)]) * 1e-3, 0., 300.); return a * a; };
  for (int j = 0; j < 14; j++) { double s = 0; for (int i = 0; i < n; i++) s += worth(l0 + j + i); s /= us + 380 + j * k.P; if (s > bv * 1.0001) bv = s, bj = j; }
  return k.T0 + double(l0 + bj) * k.P - kBefore;
}
Chip::Span Direct::field(const Stitcher::Clock &k, double t_min) const {
  const int v0 = top; if (!k.ok) return {-1, 1e6};
  // Nearly all the time, whatever is on the air; the break of 1 ms wanders so that it cannot hide the vertical sync for long.
  if (v0 < 0 || k.lost || search) { const int o = _odd++; if (o > 40 && v0 >= 0 && !k.lost) const_cast<Direct *>(this)->search = false; const double sy = k.T0 + std::floor((t_min - k.T0) / k.P - 40) * k.P; return Chip::Span{-1, o % 3 == 1 ? 10000. : 15200., sy, k.P}; }
  // The first visible lines of the two fields are 263 and 262 lines apart.
  const double sy = k.T0 + std::floor((t_min - k.T0) / k.P - 40) * k.P;
  const double l = std::floor((t_min - k.T0) / k.P) + double(k.N0) - v0 - kTop; const double f = std::floor(l / 525) * 525;
  for (double s : {f - 262, f, f + 263, f + 525}) {
    const double a = k.T0 + (s + v0 + kTop - double(k.N0)) * k.P - kBefore - 6, e = a + H / 2 * k.P + kAfter + 6;
    if (e < t_min + 2500) continue;
    return a > t_min ? Chip::Span{a, e - a, sy, k.P} : Chip::Span{-1, e - t_min, sy, k.P};
  }
  return {-1, 1e6};
}
void Direct::taken(const Stitcher::Clock &k, double t, double us) {
  const int v0 = top; if (!k.ok || v0 < 0) return; std::lock_guard<std::mutex> g(_wm);
  for (int64_t l = int64_t(std::ceil((t - 5 - k.T0) / k.P)); k.T0 + double(l) * k.P + kAfter < t + us; l++) { const int p = pair_of(k.N0 + l, v0); if (p < 0) continue; double &d = _due[size_t(p)]; if (d > -1e17 && _waits.size() < 200000) _waits.push_back(float((t - d) * 1e-3)); d = t; }
}
Direct::Wait Direct::waits() { std::vector<float> w; { std::lock_guard<std::mutex> g(_wm); w.swap(_waits); } if (w.empty()) return {0, 0, 0}; double s = 0; for (float v : w) s += v; std::sort(w.begin(), w.end()); return {s / double(w.size()), w[w.size() * 99 / 100], w.back()}; }
void Direct::copy(uint8_t *o) { if (fast && mend && flow.render(reinterpret_cast<uint32_t *>(o))) return; memcpy(o, _px.data(), size_t(W) * H * 4); }
double Direct::coverage(double now) const { int c = 0; for (double t : _t) c += now - t < 1e6; return double(c) / H; }
double Direct::refresh_s(double now) const { auto t = _t; auto q = t.begin() + H / 20; std::nth_element(t.begin(), q, t.end()); return *q < -1e17 ? 9.9 : (now - *q) * 1e-6; }
