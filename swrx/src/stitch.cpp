#include "stitch.h"
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>
namespace {
// Written so that the compiler can do four at a time. atan2: error under 2e-4 rad. sincos: for |a| < pi, under 1e-3.
inline float fatan2(float y, float x) {
  const float ax = std::fabs(x), ay = std::fabs(y), mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax, a = mn / (mx + 1e-9f), s = a * a;
  float r = ((((-0.0117719f * s + 0.0531341f) * s - 0.1329879f) * s + 0.1980f) * s - 0.3332396f) * s * a + a;
  r = ay > ax ? 1.57079637f - r : r; r = x < 0 ? 3.14159274f - r : r; return y < 0 ? -r : r;
}
inline void fsincos(float a, float &s, float &c) {
  const float h = a * .5f, q = h * h, sh = h * (1 + q * (-1.f / 6 + q * (1.f / 120 + q * (-1.f / 5040 + q / 362880)))), ch = 1 + q * (-.5f + q * (1.f / 24 + q * (-1.f / 720 + q / 40320)));
  s = 2 * sh * ch; c = 1 - 2 * sh * sh;
}
}  // namespace

void Stitcher::reset() { std::lock_guard<std::mutex> l(_m); _seen.clear(); _locked = false; _miss = 0; _buf.clear(); _odd.clear(); _when.clear(); _due.clear(); }

// The line sync in a piece. Discriminator at 20 MS/s, then the 4.7 us pulse below both its neighbours, folded over the lines.
Sync Stitcher::find_sync(const std::vector<cf> &x, double shift, int force) {
  Sync best; const int n = int(x.size()) - 1; if (n < 4000) return best;
  std::vector<float> d(n), y(n); std::vector<double> c(n + 1, 0.0);
  cf prev = x[0];
  for (int i = 0; i < n; i++) {
    const cf v = x[i + 1], m = v * std::conj(prev); prev = v;
    d[i] = fatan2(m.imag(), m.real()) * float(20.0 / 2 / M_PI) - float(shift);
    c[i + 1] = c[i] + d[i];
  }
  for (int i = 0; i < n; i++) { const int a = std::max(0, i - 3), b = std::min(n, i + 4); y[i] = float((c[b] - c[a]) / (b - a)); }
  const int lo = 40, hi = n - 160; std::vector<float> s(n, 0), pu(n), ba(n);
  for (int k = lo; k < hi; k++) {
    pu[k] = float((c[k + 85] - c[k + 10]) / 75); const float fr = float((c[k - 5] - c[k - 25]) / 20);
    ba[k] = float((c[k + 150] - c[k + 110]) / 40); s[k] = std::min(fr, ba[k]) - pu[k];
  }
  for (int pal = 0; pal < 2; pal++) {
    if ((force == 1 && pal) || (force == 2 && !pal)) continue;
    const double L = (pal ? 64.0 : 63.55556) * 20; const int m = int((hi - lo) / L); if (m < 3) continue;
    float fb = 0; int kb = -1; std::vector<float> col(m);
    for (int k = 0; k < int(L); k++) {
      for (int j = 0; j < m; j++) col[j] = s[lo + k + int(j * L + 0.5)];
      std::nth_element(col.begin(), col.begin() + (m - 1) / 2, col.end());
      if (col[(m - 1) / 2] > fb) fb = col[(m - 1) / 2], kb = lo + k;
    }
    if (kb < 0 || fb < 0.35f) continue;
    std::vector<float> t1(m), t2(m); for (int j = 0; j < m; j++) { const int k = kb + int(j * L + .5); t1[j] = pu[k]; t2[j] = ba[k]; }
    std::nth_element(t1.begin(), t1.begin() + m / 2, t1.end()); std::nth_element(t2.begin(), t2.begin() + m / 2, t2.end());
    const float mid = (t1[m / 2] + t2[m / 2]) / 2; std::vector<double> e, jx;
    for (int j = 0; j < m; j++) {
      const int k = kb + int(j * L + .5); double z = 1e9;
      for (int i = std::max(0, k - 24); i < std::min(n - 1, k + 24); i++)
        if (y[i] > mid && y[i + 1] <= mid) { const double q = i + (y[i] - mid) / (y[i] - y[i + 1]); if (std::abs(q - k) < std::abs(z - k)) z = q; }
      if (z < 1e8) { e.push_back(z - j * L); jx.push_back(j); }
    }
    if (e.size() < 3) continue;
    auto srt = e; std::sort(srt.begin(), srt.end()); const double med = srt[srt.size() / 2];
    double sx = 0, sy = 0, sxx = 0, sxy = 0, w = 0, dev = 0;
    for (size_t i = 0; i < e.size(); i++) if (std::abs(e[i] - med) < 24) { sx += jx[i]; sy += e[i]; sxx += jx[i] * jx[i]; sxy += jx[i] * e[i]; w++; dev += std::abs(e[i] - med); }
    if (w < 3) continue;
    const double sl = (w * sxy - sx * sy) / std::max(1e-9, w * sxx - sx * sx);
    const float score = fb * float(1.0 / (1.0 + std::abs(sl) / 1.0));    // the wrong standard's lines drift 9 samples each
    if (!best.ok || score > best.depth) {
      best.ok = std::abs(sl) < 3; best.pal = pal; best.depth = score; best.tip = t1[m / 2]; best.blank = t2[m / 2];
      best.at_us = (med + 1.5) / 20; best.period_us = (L + sl) / 20;
    }
  }
  return best;
}

void Stitcher::acquire() {
  int np = 0; for (auto &s : _seen) np += s.pal;
  const bool pal = np * 2 > int(_seen.size()); std::vector<double> T;
  for (auto &s : _seen) if (s.pal == pal) T.push_back(s.t);
  if (T.size() < 24) return;
  const double P0 = pal ? 64.0 : 63.55556, span = T.back() - T.front(), step = 0.1 * P0 / span; double bc = 0, bp = P0; cf bz;
  if (span < 3e5) return;
  for (double e = -3e-4; e <= 3e-4; e += step) {
    double a = 0, b = 0; const double P = P0 * (1 + e);
    for (double t : T) { const double f = 2 * M_PI * std::fmod((t - T[0]) / P, 1.0); a += std::cos(f); b += std::sin(f); }
    const double m = std::hypot(a, b) / T.size(); if (m > bc) bc = m, bp = P, bz = cf(float(a), float(b));
  }
  if (bc < 0.75) return;
  std::lock_guard<std::mutex> l(_m);
  _P = _Pf = bp; _pal = pal; _T0 = T[0] + std::arg(bz) / (2 * M_PI) * _P; _N0 = 0;
  const int64_t k = llround((T.back() - _T0) / _P); _T0 += k * _P; _N0 += k;
  _buf.assign(size_t(llround(lines() * _Pf * kFs)), cf(0, 0)); _odd = _buf; _when.assign(lines(), -1e18); _due = _when; _locked = true; _miss = 0; _v0 = -1; _vcheck = _vmiss = 0;
}

// The chip's high-pass at the channel centre (one pole near 0.5 MHz: measured from its own noise) taken back out: what it
// removed is rebuilt and added, and an FM carrier's constant size keeps that sum from wandering.
double g_fc = 0.52, g_k = 0.05;   // MHz; pull towards the carrier's size per sample
void restore_centre(std::vector<cf> &x, double fs);
static void restore_centre(std::vector<cf> &x) { restore_centre(x, Stitcher::kFs); }
struct Centre { float p, k, R; };
Centre centre_of(const cf *x, size_t n, double fs) {
  static thread_local std::vector<float> a; a.resize(n / 8); for (size_t i = 0; i < a.size(); i++) a[i] = std::norm(x[i * 8]);
  auto q = a.begin() + a.size() * 6 / 10; std::nth_element(a.begin(), q, a.end()); const float R = std::sqrt(*q);
  if (R < 60 || g_fc <= 0) return {0, 0, R};
  return {float(2 * M_PI * g_fc / fs), float(g_k * 40 / fs), R};
}
void restore_centre(std::vector<cf> &x, double fs) {
  std::vector<float> a(x.size() / 8); for (size_t i = 0; i < a.size(); i++) a[i] = std::norm(x[i * 8]);
  auto q = a.begin() + a.size() * 6 / 10; std::nth_element(a.begin(), q, a.end()); const float R = std::sqrt(*q);
  if (R < 60 || g_fc <= 0) return;                    // weak: the size says nothing
  const float p = float(2 * M_PI * g_fc / fs), k = float(g_k * 40 / fs);
  // Eight parts side by side, each with a run-up into the part before: the state forgets its start within some 100 samples.
  constexpr int L = 8, UP = 384; if (x.size() >= 6000) {
    const int n = int(x.size()), m = (n + L - 1) / L; static thread_local std::vector<cf> in; in.assign(x.begin(), x.end());
    float Mr[L] = {}, Mi[L] = {}; const float *s = reinterpret_cast<const float *>(in.data()); float *d = reinterpret_cast<float *>(x.data()); int at[L]; for (int l = 0; l < L; l++) at[l] = l * m;
    int j0 = -UP;
#ifdef __ARM_NEON
    { const float32x4_t w = vdupq_n_f32(1 + .5f * p), P = vdupq_n_f32(p), RR = vdupq_n_f32(R), one = vdupq_n_f32(1), neg = vdupq_n_f32(-1), tiny = vdupq_n_f32(1e-3f), kk = vdupq_n_f32(k); float32x4_t ar = vdupq_n_f32(0), ai = ar, br = ar, bi = ar; const int end = n - (L - 1) * m;       // the last part is the shortest
      for (int j = -UP; j < end; j++) {
        if (j == 0) { ar = vsetq_lane_f32(0, ar, 0); ai = vsetq_lane_f32(0, ai, 0); }
        const float *q = s + 2 * j; const float *q0 = j < 0 ? s : q; const ptrdiff_t M = 2 * m;
        const float32x4_t u0 = vcombine_f32(vld1_f32(q0), vld1_f32(q + M)), u1 = vcombine_f32(vld1_f32(q + 2 * M), vld1_f32(q + 3 * M)), u2 = vcombine_f32(vld1_f32(q + 4 * M), vld1_f32(q + 5 * M)), u3 = vcombine_f32(vld1_f32(q + 6 * M), vld1_f32(q + 7 * M));
        auto step = [&](float32x4_t yr, float32x4_t yi, float32x4_t &mr, float32x4_t &mi, float *o0, float *o1, float *o2, float *o3) {
          const float32x4_t r = vfmaq_f32(mr, yr, w), i = vfmaq_f32(mi, yi, w), z = vfmaq_f32(vfmaq_f32(tiny, r, r), i, i); float32x4_t e = vrsqrteq_f32(z); e = vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(z, e), e));
          const float32x4_t g = vmulq_f32(kk, vmaxq_f32(neg, vminq_f32(one, vsubq_f32(vmulq_f32(RR, e), one)))); mr = vfmaq_f32(vfmaq_f32(mr, P, yr), g, r); mi = vfmaq_f32(vfmaq_f32(mi, P, yi), g, i);
          if (o0) { const float32x4_t lo = vzip1q_f32(r, i), hi = vzip2q_f32(r, i); vst1_f32(o0, vget_low_f32(lo)); vst1_f32(o1, vget_high_f32(lo)); vst1_f32(o2, vget_low_f32(hi)); vst1_f32(o3, vget_high_f32(hi)); } };
        float *o = j < 0 ? nullptr : d + 2 * j; auto at_ = [&](int l) { return o ? o + l * M : nullptr; };
        step(vuzp1q_f32(u0, u1), vuzp2q_f32(u0, u1), ar, ai, at_(0), at_(1), at_(2), at_(3)); step(vuzp1q_f32(u2, u3), vuzp2q_f32(u2, u3), br, bi, at_(4), at_(5), at_(6), at_(7)); }
      j0 = std::max(0, end); vst1q_f32(Mr, ar); vst1q_f32(Mi, ai); vst1q_f32(Mr + 4, br); vst1q_f32(Mi + 4, bi); }
#endif
    for (int j = j0; j < m; j++) {
      float yr[L], yi[L], r[L], i[L], q[L]; for (int l = 0; l < L; l++) { const int u = std::clamp(at[l] + j, 0, n - 1); yr[l] = s[2 * u]; yi[l] = s[2 * u + 1]; }
      for (int l = 0; l < L; l++) { r[l] = yr[l] * (1 + .5f * p) + Mr[l]; i[l] = yi[l] * (1 + .5f * p) + Mi[l]; q[l] = r[l] * r[l] + i[l] * i[l] + 1e-3f; }
#ifdef __ARM_NEON
      for (int l = 0; l < L; l += 4) { const float32x4_t v = vld1q_f32(q + l); float32x4_t e = vrsqrteq_f32(v); e = vmulq_f32(e, vrsqrtsq_f32(vmulq_f32(v, e), e)); vst1q_f32(q + l, e); }
#else
      for (int l = 0; l < L; l++) q[l] = 1 / std::sqrt(q[l]);
#endif
      for (int l = 0; l < L; l++) { float g = R * q[l] - 1; g = g > 1 ? 1 : g; g = g < -1 ? -1 : g; g *= k; Mr[l] += p * yr[l] + g * r[l]; Mi[l] += p * yi[l] + g * i[l]; }
      if (j < 0) { if (j + 1 == 0) { Mr[0] = Mi[0] = 0; } continue; }
      for (int l = 0; l < L; l++) if (const int u = at[l] + j; u < n) { d[2 * u] = r[l]; d[2 * u + 1] = i[l]; }
    }
    return;
  }
  float mr = 0, mi = 0;
  for (auto &v : x) {
    const float yr = v.real(), yi = v.imag(), hr = 0.5f * p * yr, hi = 0.5f * p * yi;
    const float r = yr + mr + hr, i = yi + mi + hi, e = std::sqrt(r * r + i * i) + 1e-3f, g = k * std::clamp((R - e) / e, -1.f, 1.f);
    v = cf(r, i); mr += p * yr + g * r; mi += p * yi + g * i;
  }
}

// The vertical sync in the stored frame: lines that stay at the sync level for most of both halves. One field's starts with
// a line, the other's half a line in; the first kind is returned.
int Stitcher::find_top() const {
  const int n = lines(); const size_t N = _buf.size(); if (!N) return -1; std::vector<uint8_t> a(n), b(n);
  auto low = [&](double us) { size_t i = size_t(us * kFs) % N; int c = 0; for (int k = 0; k < 360; k += 4) { const size_t j = (i + k) % N, q = (j + 1) % N; const cf m = _buf[q] * std::conj(_buf[j]); c += fatan2(m.imag(), m.real()) * float(kFs / 2 / M_PI) < _mid; } return c > 66; };      // of 90
  for (int s = 0; s < n; s++) { a[s] = low(s * _Pf + 7); b[s] = low(s * _Pf + _Pf / 2 + 6); }
  int at = -1; for (int s = 0; s < n; s++) if (!b[(s + n - 1) % n] && a[s] && b[s] && a[(s + 1) % n] && b[(s + 1) % n]) { if (at >= 0) return -1; at = s; }
  return at;
}
int Stitcher::twin(int slot) const {
  const int v = _v0; if (!_fast || v < 0) return -1;
  const int n = lines(), h = (n + 1) / 2, r = (slot - v + n) % n, lo = _pal ? 22 : 15, hi = _pal ? 308 : 258;    // lines with picture
  return r >= lo && r <= hi ? (slot + h) % n : r >= lo + h && r <= hi + h ? (slot + n - h) % n : -1;
}

bool Stitcher::add(const Piece &p, double shift) {
  if (p.bad) { _placed = 0; return false; }
  Piece q = p; const Sync s = prep(q, shift, _std_force); return put(q, s, shift);
}
Sync Stitcher::prep(Piece &p, double shift, int force) { restore_centre(p.x); return find_sync(p.x, shift, force); }
Stitcher::Track Stitcher::track(double t, const Sync &s) {
  if (!_locked) return Miss;
  if (s.ok) { const double T = t + s.at_us; const int64_t k = llround((T - _T0) / _P); const double err = T - (_T0 + k * _P); const bool lost = _miss > kLost;
    // Long and short recordings give their start some 3 us apart, and a camera that was off comes back anywhere: the grid moves over, but
    // only when three pieces agree, for noise shows syncs too.
    if (lost || (_miss > 4 && std::abs(err) >= 1.2)) {
      const double d = T - _cT, e = d - std::round(d / _P) * _P; _agree = std::abs(d) < 6e4 && std::abs(e) < .8 ? _agree + 1 : 0; _cT = T;
      if (_agree >= 2) { std::lock_guard<std::mutex> l(_m); _T0 = T; _N0 += k; _miss = 0; _agree = 0; if (lost) _settle = 300; return !lost && std::abs(err) < 9 ? On : std::abs(err) < 2 ? Back : Moved; }
    } else if (std::abs(err) < 2.0) {
      // The chip's times are whole microseconds, so err holds up to 0.6 us that say nothing about the period: that one follows over half a second.
      // It has to hold for a whole field: 0.002 us off is half a microsecond there. k < 0: a piece from before the last one.
      const double g = _settle > 0 ? _settle--, 1e-3 : 1e-4;
      std::lock_guard<std::mutex> l(_m); if (k) _P += (k > 0 ? g : -g) * err; _T0 = T - err * 0.6; _N0 += k; _miss = 0; return On; } }
  if (++_miss > 8000) { if (getenv("SWRX_RATE")) fprintf(stderr, "lock lost at %.0f: ok %d depth %.2f\n", t, s.ok, s.depth); reset(); }       // 10 s
  return Miss;
}
bool Stitcher::put(const Piece &p, const Sync &s, double shift) {
  _placed = 0; const std::vector<cf> &x = p.x; const double T = p.t + s.at_us;
  if (!_locked) {
    if (s.ok) { _seen.push_back({T, s.pal}); while (_seen.size() > 24 && s.ok && T - _seen.front().t > 6e5) _seen.pop_front(); if (++_tries % 6 == 0) acquire(); }
    return false;
  }
  double tl = 0; bool on = false;
  if (s.ok && s.pal == _pal) {
    const int64_t k = llround((T - _T0) / _P); const double err = T - (_T0 + k * _P);
    if (std::abs(err) < 2.0) {
      std::lock_guard<std::mutex> l(_m);
      if (k) _P += std::clamp(0.05 * err / double(k), -2e-5 * _P, 2e-5 * _P);
      _T0 = T - err * 0.7; _N0 += k; _miss = 0; on = true; tl = T;
    }
  }
  if (getenv("SWRX_LOG")) fprintf(stderr, "P %.0f ok %d err %.2f on %d depth %.2f took %d want %.0f core %d\n", p.t, s.ok, s.ok ? std::remainder(T - _T0, _P) : 0., on, s.depth, p.took, p.x.size() / 20., p.core);
  if (!on) {
    const int many = _dense ? 6 : 1;
    if (++_miss > 25 * many) { reset(); return false; }
    if (_miss > 8 * many) return false;                      // the clock carries a few: the vertical interval shows no plain sync
    tl = _T0 + std::floor((p.t - _T0) / _P + 1) * _P;
  }
  if (on) _scale += .02 * (std::clamp(s.period_us / _P, .998, 1.002) - _scale);     // the chip's true sample rate over the nominal one
  if (on) { const float m = (s.tip + s.blank) / 2 + float(shift); _mid = _mid ? _mid + .1f * (m - _mid) : m; }
  place(x, p.t, tl);
  if (_fast && ++_vcheck % (_v0 < 0 ? 20 : 200) == 0 && coverage() >= 1) { const int v = find_top(); if (v >= 0) _v0 = v, _vmiss = 0; else if (++_vmiss > 3) _v0 = -1; }
  { std::lock_guard<std::mutex> l(_m); const int n = lines(); const int64_t k0 = llround((p.t - _T0) / _P); for (int i = -1; i < piece_lines() + 2; i++) { const int s = int(((_N0 + k0 + i) % n + n) % n); if (_when[s] < p.t - 1 && _due[s] <= p.t + 200 && _due[s] > _when[s]) _due[s] = _when[s]; } }      // planned but not caught
  return true;
}

// The colour carrier in a piece. _z: its part of the carrier's phase (radians), as a turning vector. w, beta: the burst's
// phase is w * sample + beta. False without a steady burst.
bool Stitcher::chroma(const std::vector<cf> &x, double t0, double tl, double fs, double &w, double &beta) {
  constexpr int H = 16, T = 2 * H + 1; static float gr[T], gi[T];
  static const bool once = [] {     // band-pass at 3.58 MHz, 1.4 MHz wide, times 1 / (j 2 sin(w/2)): frequency steps back to phase
    double re[T] = {}, im[T] = {}; const int M = 800;
    for (int m = 0; m < M; m++) { const double f = 2.38 + 2.4 * m / M, u = std::abs(f - 3.5795), a = u < .55 ? 1 : u > 1.15 ? 0 : .5 + .5 * std::cos(M_PI * (u - .55) / .6), o = 2 * M_PI * f / kFs, g = 2 * a / (2 * std::sin(o / 2)) * (2.4 / M) / kFs;
      for (int k = -H; k <= H; k++) { const double ph = o * (k - .5) - M_PI / 2; re[k + H] += g * std::cos(ph); im[k + H] += g * std::sin(ph); } }
    for (int k = 0; k < T; k++) { const double wn = .54 + .46 * std::cos(M_PI * (k - H) / (H + 1)); gr[k] = float(re[k] * wn); gi[k] = float(im[k] * wn); } return true; }(); (void)once;
  const int n = int(x.size()); _d.assign(n + T, 0.f); _z.assign(n, cf());
  for (int i = 0; i + 1 < n; i++) { const float a = x[i + 1].real() * x[i].real() + x[i + 1].imag() * x[i].imag(), b = x[i + 1].imag() * x[i].real() - x[i + 1].real() * x[i].imag(); _d[i + H] = fatan2(b, a); }
  // z[i] = sum over k of g[k] d[i - k], d[i] being the step from i to i + 1
  for (int i = H; i < n - H; i++) { float a = 0, b = 0; const float *q = &_d[i]; for (int k = 0; k < T; k++) { a += gr[T - 1 - k] * q[k]; b += gi[T - 1 - k] * q[k]; } _z[i] = cf(a, b); }
  w = 2 * M_PI * 227.5 / (_P * fs); std::complex<double> sum = 0; double mag = 0;
  for (int64_t k = int64_t(std::ceil((t0 - tl) / _P)); ; k++) {
    const int a = int((tl + k * _P + 5.7 - t0) * fs), b = int((tl + k * _P + 7.3 - t0) * fs); if (b >= n - H) break; if (a < H) continue;
    std::complex<double> l = 0; for (int i = a; i < b; i++) l += std::complex<double>(_z[i]) * std::polar(1.0, -w * i); sum += l / (std::abs(l) + 1e-9); mag++;
  }
  _burst = mag ? float(std::abs(sum) / mag) : 0.f; beta = std::arg(sum); return mag > 3 && _burst > .7f;
}

void Stitcher::place(const std::vector<cf> &x, double t0, double tl) {
  double w0 = 0, beta = 0; const bool col = _colour && !_pal && chroma(x, t0, tl, kFs * _scale, w0, beta);
  std::lock_guard<std::mutex> l(_m);
  const int n = lines(); const double fs = kFs * _scale; const int64_t kl = llround((tl - _T0) / _P); constexpr double kLead = 1.2;   // joints in the front porch
  const double wb = 2 * M_PI * (227.5 * 525) / double(_buf.size());
  int64_t k = kl - int64_t(std::ceil((tl - kLead - t0) / _P)); while (tl + (k - kl) * _P - kLead < t0 + 0.25) k++;
  for (;; k++) {
    const double a = (tl + (k - kl) * _P - kLead - t0) * fs; const int64_t i0 = llround(a); const int len = int(_P * kFs) + 2;
    if (i0 + len > int64_t(x.size()) - 4) break;
    const int line = int(((_N0 + k) % n + n) % n), other = twin(line); const size_t N = _buf.size();
   for (int slot : {line, other}) {
    if (slot < 0) continue;
    size_t w = size_t(llround((slot * _Pf - kLead) * kFs) + int64_t(N)) % N;
    if (!col) for (int i = 0; i < len; i++) { _odd[w] = _buf[w] = x[i0 + i]; if (++w == N) w = 0; }
    else {      // turn the colour to where an unbroken carrier would have it at this place of the frame; the other copy half a cycle on
      const double e0 = std::remainder(wb * double(w) - w0 * double(i0) - beta, 2 * M_PI);
      cf ev[1400], od[1400]; const float *zp = reinterpret_cast<const float *>(&_z[i0]), *xp = reinterpret_cast<const float *>(&x[i0]); float *ep = reinterpret_cast<float *>(ev), *op = reinterpret_cast<float *>(od);
      // The chip's rate is not quite the frame's (it follows the tuned frequency), so the angle also moves along the line:
      // 0.07 % is 45 degrees of hue by its end.
      for (int s = 0; s < len; s += 32) {
       const cf e = std::polar(1.f, float(e0 + (wb - w0) * (s + 16))), r0 = e - 1.f, r1 = -e - 1.f; const float ar = r0.real(), ai = r0.imag(), br = r1.real(), bi = r1.imag(); const int to = std::min(len, s + 32);
       for (int i = s; i < to; i++) {
        const float zr = zp[2 * i], zi = zp[2 * i + 1], vr = xp[2 * i], vi = xp[2 * i + 1]; float ca, sa, cb, sb; fsincos(std::clamp(zr * ar - zi * ai, -3.f, 3.f), sa, ca); fsincos(std::clamp(zr * br - zi * bi, -3.f, 3.f), sb, cb);
        ep[2 * i] = vr * ca - vi * sa; ep[2 * i + 1] = vr * sa + vi * ca; op[2 * i] = vr * cb - vi * sb; op[2 * i + 1] = vr * sb + vi * cb;
       }
      }
      for (int i = 0; i < len; i++) { _buf[w] = ev[i]; _odd[w] = od[i]; if (++w == N) w = 0; }
    }
    _when[slot] = t0;
   }
    _t_new = t0; _placed++;
  }
}
double Stitcher::coverage() const { std::lock_guard<std::mutex> l(_m); if (_when.empty()) return 0; int c = 0; for (double w : _when) c += w > -1e17; return double(c) / _when.size(); }
double Stitcher::refresh_s() const {
  std::lock_guard<std::mutex> l(_m); if (_when.empty()) return 0; auto w = _when; auto q = w.begin() + w.size() / 20;   // 95 % of the lines are newer
  std::nth_element(w.begin(), q, w.end()); return *q < -1e17 ? 0 : (_t_new - *q) * 1e-6;
}
void Stitcher::copy(size_t at, cf *out, size_t n) { std::lock_guard<std::mutex> l(_m); const size_t N = _buf.size(); if (!N) { std::fill(out, out + n, cf()); return; } at %= 2 * N; for (size_t i = 0; i < n; i++) { out[i] = at < N ? _buf[at] : _odd[at - N]; if (++at == 2 * N) at = 0; } }
void Stitcher::print_stale() const {
  std::lock_guard<std::mutex> l(_m); printf("stale lines (age s):");
  for (int i = 0; i < int(_when.size()); i++) if (_t_new - _when[i] > 1.2e6) printf(" %d(%.1f)", i, (_t_new - _when[i]) * 1e-6);
  puts("");
}
void Stitcher::unplan() { std::lock_guard<std::mutex> l(_m); for (size_t i = 0; i < _due.size(); i++) if (_due[i] == _planned) _due[i] = _when[i]; }
double Stitcher::plan(double t_min, double cycle) {
  std::lock_guard<std::mutex> l(_m); if (!_locked) return -1;
  const int n = lines(), w = piece_lines(); constexpr double kFront = 1.2 + 1.1;      // joint and margin ahead of the first sync
  const int64_t l0 = int64_t(std::ceil((t_min + kFront + 1 - _T0) / _P)); double bv = -1; int bj = 0;
  auto age = [&](int64_t k) { const int s = int(((_N0 + k) % n + n) % n); return std::min(3e6, t_min - _due[s]) * (_fast && _v0 >= 0 && twin(s) < 0 ? .2 : 1.); };   // sync lines all look alike
  double sum = 0; for (int i = 0; i < w; i++) sum += age(l0 + i);
  for (int j = 0; j < n; j++) {
    const double v = sum / (cycle + j * _P); if (v > bv) bv = v, bj = j;
    sum += age(l0 + j + w) - age(l0 + j);
  }
  for (int i = 0; i < w; i++) { const int s = int(((_N0 + l0 + bj + i) % n + n) % n), o = twin(s); _due[s] = _planned = t_min + bj * _P; if (o >= 0) _due[o] = _due[s]; }
  return std::floor(_T0 + (l0 + bj) * _P - kFront);
}
