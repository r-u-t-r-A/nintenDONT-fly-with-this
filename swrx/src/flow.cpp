#include "flow.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
#ifdef FLOW_TIME
#include <chrono>
#include <cstdio>
static double g_t[6]; static int g_far, g_cmp; static double tick() { static auto z = std::chrono::steady_clock::now(); const auto n = std::chrono::steady_clock::now(); const double d = std::chrono::duration<double, std::milli>(n - z).count(); z = n; return d; }
#define TICK(i) g_t[i] += tick()
static struct Tell { ~Tell() { printf("ms in all: compare %.0f writing %.0f solve %.0f paint %.0f; far %d of %d\n", g_t[0], g_t[1], g_t[2], g_t[3], g_far, g_cmp); } } g_tell;
#else
#define TICK(i)
#endif
namespace {
constexpr int SL = 4;      // fewer rows than this are not worth showing
constexpr double P0 = .01, P1 = .2, L0 = .4, L1 = 3;      // how little the speed, and how it differs across the picture, may be and may change
constexpr int kEdge = 8;               // the picture's own dark border
constexpr int BW = 60, BN = 6;        // blocks of a stripe, in half pixels
inline int sad(const uint8_t *a, const uint8_t *b, int n) { int s = 0; for (int i = 0; i < n; i++) s += std::abs(int(a[i]) - int(b[i])); return s; }
#ifdef __ARM_NEON
inline int sad60(const uint8_t *a, const uint8_t *b, int n) { uint16x8_t s = vdupq_n_u16(0); int i = 0; for (; i + 16 <= n; i += 16) { const uint8x16_t u = vld1q_u8(a + i), v = vld1q_u8(b + i); s = vabal_u8(s, vget_low_u8(u), vget_low_u8(v)); s = vabal_high_u8(s, u, v); } int t = vaddlvq_u16(s); for (; i < n; i++) t += std::abs(int(a[i]) - int(b[i])); return t; }
#else
inline int sad60(const uint8_t *a, const uint8_t *b, int n) { return sad(a, b, n); }
#endif
}
void Flow::reset() { std::lock_guard l(_m); _made = false; _new.clear(); _seen.clear(); memset(_v, 0, sizeof _v); _tl = -1e18; }
void Flow::put(int y, double t, const uint32_t *px) {
  // Rows that would only disturb. Noise is rough everywhere, writing only in places: so the second smoothest of eight parts counts, against
  // what is usual (in a weak signal every row is noisy and is shown).
  { int m = 0, g[W / 2]; float ro[8], hu[8]; for (int i = 0; i < W / 2; i++) g[i] = int(px[2 * i] >> 8 & 255), m += g[i];
    for (int k = 0; k < 8; k++) { int e = 0, h = 0; for (int i = 45 * k + 1; i < 45 * k + 44; i++) e += std::abs(2 * g[i] - g[i - 1] - g[i + 1]); for (int i = 45 * k; i + 3 < 45 * k + 45; i += 3) { const int a = int(px[2 * i] & 255) - g[i], b = int(px[2 * i + 6] & 255) - g[i + 3]; h += std::abs(a - b); } ro[k] = float(e) / 43; hu[k] = float(h) / 14; }
    std::nth_element(ro, ro + 1, ro + 8); std::nth_element(hu, hu + 2, hu + 8); const bool dark = m < 12 * (W / 2); std::lock_guard l(_m);
    const bool noisy = ro[1] > std::max(15.f, 2.2f * _rough) || hu[2] > std::max(18.f, 2.5f * _hue); _rough += .003f * (std::min(ro[1], 60.f) - _rough); _hue += .003f * (std::min(hu[2], 80.f) - _hue); _dark += .003f * (float(dark) - _dark);
    if (y < 2 || noisy || (dark && _dark < .15f)) return; }      // half a line of the blanking; noise; black rows in a picture that is not
  int s; { std::lock_guard l(_m);
    if (!_made) { _made = true; _at.assign(H / 2, 0); _old.assign(H / 2, -1); _dark = 0; _free.clear(); for (int i = 0; i < int(_row.size()); i++) { if (i < H / 2) { _at[size_t(i)] = i; _row[size_t(i)].t = -1e18; std::fill_n(_row[size_t(i)].px, W + 2, 0xff000000u); memset(_row[size_t(i)].lu, 0, HW); memset(_row[size_t(i)].was, 0, HW); memset(_row[size_t(i)].lc, 0, HW / 4); memset(_row[size_t(i)].fix, 0, HW); std::fill_n(_row[size_t(i)].raw, W, 0xff000000u); } else _free.push_back(i); } }
    if (_free.empty()) return; s = _free.back(); _free.pop_back(); }
  Row &r = _row[size_t(s)]; r.t = t; r.odd = y & 1; memcpy(r.px, px, W * 4); r.px[W] = r.px[W + 1] = px[W - 1];
  for (int i = 0; i < HW; i++) { const uint32_t a = px[2 * i], b = px[2 * i + 1]; r.lu[i] = uint8_t(((a & 255) + (b & 255) + 2 * (a >> 8 & 255) + 2 * (b >> 8 & 255) + (a >> 16 & 255) + (b >> 16 & 255)) >> 3); }
  memcpy(r.raw, px, W * 4); memcpy(r.was, r.lu, HW); for (int i = 0; i < HW / 4; i++) r.lc[i] = uint8_t((r.lu[4 * i] + r.lu[4 * i + 1] + r.lu[4 * i + 2] + r.lu[4 * i + 3] + 2) >> 2);
  std::lock_guard l(_m); _new.push_back({y, t, s});
}
void Flow::shift(double t0, double t1, float x, float y, float &dx, float &dy) const {
  float s[2] = {0, 0}; const double o = std::min((_now - t0) / kStep, double(K)), e = (_now - t1) / kStep;      // e below 0: after the last fit, on at the last speed
  for (int k = 0; k < K; k++) { const double f = std::min(o, k + 1.) - (k ? std::max(e, double(k)) : e); if (f <= 0) { if (o < k) break; continue; } for (int a = 0; a < 2; a++) s[a] += float(f) * (_v[a][0][K - 1 - k] + x * _v[a][1][K - 1 - k] + y * _v[a][2][K - 1 - k]); }
  dx = s[0]; dy = s[1];
}
// Nothing moves: the row takes over part of the row before it at the same place, which takes noise away. Only where the two, looked at over
// a few pixels, are the same but for noise; what changes shows at once.
static void calm(uint32_t *px, const uint32_t *old, int A, int T) {
  constexpr int W = 720; uint8_t *n = reinterpret_cast<uint8_t *>(px); const uint8_t *o = reinterpret_cast<const uint8_t *>(old); int16_t d[W + 8]; for (int i = 0; i < W; i++) d[i + 4] = int16_t(2 * n[4 * i + 1] + n[4 * i] + n[4 * i + 2] - 2 * o[4 * i + 1] - o[4 * i] - o[4 * i + 2]);
  for (int i = 0; i < 4; i++) d[i] = d[4], d[W + 4 + i] = d[W + 3];
  for (int i = 0; i < W; i++) { int s = 0, m = 0; for (int k = 0; k < 8; k++) s += d[i + k], m += std::abs(d[i + k]); const int e = (std::abs(s) * 2 + m) / 32; const int w = std::clamp(A * (2 * T - e) / T, 0, A); for (int c = 0; c < 3; c++) n[4 * i + c] = uint8_t((n[4 * i + c] * (16 - w) + o[4 * i + c] * w + 8) >> 4); }
}
// Writing on the picture (the flight data) stays while the rest moves: bright, thin, and where it was before. fix: how often so far (up to
// 40; writing that blinks is not forgotten at once), 64: bright and thin now, 128: belongs to it, dark outlines included.
void Flow::learn(Row &n, const Row &o, bool moving) const {
  for (int i = 0; i < HW; i++) { int f = o.fix[i] & 63; const int v = n.was[i]; bool lit = false; if (v > 150) { int lo = 255; for (int e = std::max(0, i - 8); e <= std::min(HW - 1, i + 8); e++) lo = std::min(lo, int(n.was[e])); lit = lo < v - 45; }
    if (lit && (o.fix[i] & 64) && std::abs(v - o.was[i]) < 40) f = moving ? std::min(40, f + 2) : std::max(f, std::min(3, f + 1)); else if (!lit && f) f = std::max(0, f - (moving ? 1 : 0)); n.fix[i] = uint8_t(f | (lit ? 64 : 0)); }
}
// The row to be moved about gets the picture from both sides instead of the writing.
void Flow::clear(int g) {
  Row &n = _row[size_t(_at[size_t(g)])]; uint8_t m[HW + 4] = {}; bool any = false; const int V = 1;
  for (int d = -V; d <= V; d++) { if (g + d < 0 || g + d >= H / 2) continue; const Row &o = _row[size_t(_at[size_t(g + d)])]; for (int i = 0; i < HW; i++) if ((o.fix[i] & 64) && (o.fix[i] & 63) >= 10) m[i] = m[i + 1] = m[i + 2] = m[i + 3] = m[i + 4] = 1, any = true; }
  n.any = any; if (!any) return; for (int i = 0; i < HW; i++) if (m[i + 2]) n.fix[i] |= 128;
  for (int i = 0; i < HW;) { if (n.fix[i] < 128) { i++; continue; } int e = i; while (e < HW && n.fix[e] >= 128) e++;
    const int l = 2 * i - 1, r = 2 * e; const uint32_t a = l >= 0 ? n.px[l] : r < W ? n.px[r] : 0xff000000u, b = r < W ? n.px[r] : a;
    for (int k = 2 * i; k < 2 * e; k++) { const int w = (k - l) * 256 / (r - l); uint32_t q = 0xff000000u; for (int c = 0; c < 24; c += 8) q |= uint32_t((int(a >> c & 255) * (256 - w) + int(b >> c & 255) * w) >> 8) << c; n.px[k] = q; }
    for (int k = i; k < e; k++) n.lu[k] = uint8_t(n.px[2 * k] >> 8 & 255);
    i = e; }
  for (int i = 0; i < HW / 4; i++) n.lc[i] = uint8_t((n.lu[4 * i] + n.lu[4 * i + 1] + n.lu[4 * i + 2] + n.lu[4 * i + 3] + 2) >> 2);
}
std::vector<Flow::Run> Flow::strips(int gen, int least) const {
  std::vector<Run> v; const auto &m = gen ? _at : _old;
  for (int a = 0; a < H / 2;) { if (m[size_t(a)] < 0) { a++; continue; } const double t = _row[size_t(m[size_t(a)])].t; int b = a + 1; while (b < H / 2 && m[size_t(b)] >= 0 && std::abs(_row[size_t(m[size_t(b)])].t - _row[size_t(m[size_t(b - 1)])].t - 63.56) < 25) b++; if (b - a >= least) v.push_back({a, b, t, !gen}); a = b; }
  return v;
}
// A new stripe against the older ones around it.
void Flow::compare(const std::vector<int> &g, const std::vector<int> &slot) {
  const int n = int(g.size()); if (n < 5) return; const Row &r0 = _row[size_t(slot[0])]; const double t1 = _row[size_t(slot[size_t(n / 2)])].t;
  bool edges[BN]; for (int q = 0; q < BN; q++) { int e = 0; for (int i = 0; i < n; i += 2) { const uint8_t *u = _row[size_t(slot[size_t(i)])].lu + q * BW; e = std::max(e, sad60(u, u + 6, BW - 6)); } edges[q] = e > 5 * (BW - 6); }      // something to hold on to
  float G[BN][3] = {}; for (int i = 1; i + 1 < n; i++) { const uint8_t *u = _row[size_t(slot[size_t(i - 1)])].lu, *m = _row[size_t(slot[size_t(i)])].lu, *d = _row[size_t(slot[size_t(i + 1)])].lu;       // brightness steps: a px, a row
    for (int q = 0; q < BN; q++) { int xx = 0, xy = 0, yy = 0; for (int k = q * BW + 1; k < q * BW + BW - 1; k++) { const int a = m[k + 1] - m[k - 1], b = d[k] - u[k]; xx += a * a; xy += a * b; yy += b * b; } const float f = 1.f / float((n - 2) * (BW - 2)); G[q][0] += float(xx) * f / 16; G[q][1] += float(xy) * f / 8; G[q][2] += float(yy) * f / 4; } }
  for (auto &e : G) e[0] = std::max(0.f, e[0] - .8f), e[2] = std::max(0.f, e[2] - 3.f); 
  const float ym = (g[size_t(n / 2)] - H / 4) / float(H / 4); std::vector<Run> rs = strips(1, 5); { auto o = strips(0, 5); rs.insert(rs.end(), o.begin(), o.end()); }
  std::erase_if(rs, [&](const Run &r) { const double age = t1 - r.t; if (age < 8000 || age > 7 * kStep) return true; float px, py; shift(r.t, t1, 0, ym, px, py); const int c = int(std::lround(py)); return r.a + c > g.back() + 4 || r.b - 1 + c < g[0] - 4; });
  std::sort(rs.begin(), rs.end(), [](auto &a, auto &b) { return a.t > b.t; }); if (rs.size() > 4) rs.resize(4);
  for (const Run &run : rs) { const int a = run.a, b = run.b; const double t = run.t; const auto &map = run.old ? _old : _at; const int odd = _row[size_t(map[size_t(a)])].odd;
    for (int q = 0; q < BN; q++) {
      if (!edges[q] || G[q][0] + .25f * G[q][2] <= .2f) continue;
      const int x0 = q * BW; const float x = (x0 + BW / 2 - HW / 2) / float(HW / 2), y = (g[size_t(n / 2)] - H / 4) / float(H / 4); float px, py; shift(t, t1, x, y, px, py);
      const int cx = int(std::lround(px / 2)), cy = int(std::lround(py)); constexpr int RX = 72, RY = 7; float best = 1e9f; int bx = 0, by = 0;
      static thread_local float c[2 * RX + 1][2 * RY + 1]; for (auto &v : c) std::fill_n(v, 2 * RY + 1, -1.f);
      auto cost = [&](int dx, int dy, bool rough) {      // new(x, y) = old(x - dx, y - dy); rough: in steps of four
        const int k = rough ? 4 : 1, X0 = x0 / k, X1 = (x0 + BW) / k, HX = HW / k, sx = (cx + dx) / k, sy = cy + dy, xa = std::max({X0, sx, 0}), xb = std::min({X1, HX + sx, HX}); if (xb - xa < 36 / k) return 1e9f; int rows = 0, s = 0;
        for (int i = 0; i < n; i++) { const int o = g[size_t(i)] - sy; if (o < a || o >= b) continue; const Row &N = _row[size_t(slot[size_t(i)])], &O = _row[size_t(map[size_t(o)])]; s += rough ? sad(N.lc + xa, O.lc + xa - sx, xb - xa) : sad60(N.lu + xa, O.lu + xa - sx, xb - xa); rows++; }
        return rows < 4 ? 1e9f : float(s) / float(rows * (xb - xa)); };
      auto at = [&](int dx, int dy) { if (dx < -RX || dx > RX || dy < -RY || dy > RY) return 1e9f; float &v = c[dx + RX][dy + RY]; if (v < 0) v = cost(dx, dy, false); return v; };
      auto near = [&](int ux, int uy) { float v = at(ux, uy); for (int step = 4; step; step /= 2) for (int turn = 0; turn < 12; turn++) { int vx = ux, vy = uy; for (int d = 0; d < 6; d++) { const int ex = ux + (d == 0 || d == 4 ? step : d == 1 || d == 5 ? -step : 0), ey = uy + (d == 2 || d == 4 ? 1 : d == 3 || d == 5 ? -1 : 0); const float e = at(ex, ey); if (e < v) v = e, vx = ex, vy = ey; } if (vx == ux && vy == uy) break; ux = vx; uy = vy; } return std::array<float, 3>{v, float(ux), float(uy)}; };
      const auto home = near(0, 0); best = home[0]; bx = int(home[1]); by = int(home[2]);
      if (best > 5 && _far++ < 20) {      // not good where it was expected: look further
        float rb = 1e9f; int rx = 0, ry = 0; for (int dy = -6; dy <= 6; dy++) for (int dx = -64; dx <= 64; dx += 4) { const float v = cost(dx, dy, true) + .01f * float(std::abs(dx) / 4 + std::abs(dy)); if (v < rb) rb = v, rx = dx, ry = dy; }
        if (rb < 1e8f) { const auto far = near(rx, ry); if (far[0] < .8f * best - .5f) best = far[0], bx = int(far[1]), by = int(far[2]); } }
      if (best > 1e8f || std::abs(bx) >= RX - 1) continue;
      auto para = [&](float l, float m0, float r) { const float k = l + r - 2 * m0; return k > 1e-3f ? std::clamp(.5f * (l - r) / k, -.5f, .5f) : 0.f; };
      const float xl = at(bx - 1, by), xr = at(bx + 1, by), yl = at(bx, by - 1), yr = at(bx, by + 1); if (xl > 1e8f || xr > 1e8f) continue;
      const float ky = yl < 1e8f && yr < 1e8f ? yl + yr - 2 * best : 0;
      Seen s; s.x = x; s.y = y; s.t0 = t; s.t1 = t1; s.dx = 2 * (cx + bx + para(xl, best, xr)); s.dy = cy + by + (ky > 0 ? para(yl, best, yr) : 0) + .5f * float(r0.odd - odd);
      const float k = 10.f / ((best + 2) * (best + 2)), tr = std::max(1.f, k * (G[q][0] + .25f * G[q][2])), u = k / tr; s.wx = G[q][0] * u; s.wxy = G[q][1] * u; s.wy = G[q][2] * u; _seen.push_back(s);
    }
  }
}
// Speeds that explain the comparisons: least squares, those that do not fit count less and less. Both directions at once: along a slanting edge
// a comparison only knows the two together.
void Flow::solve(double now) {
  _now = now; std::erase_if(_seen, [&](const Seen &s) { return now - s.t1 > 5 * kStep || now - s.t0 > K * kStep; }); constexpr int N = 3 * K; found = int(_seen.size());
  // Unknowns: for each step, 3 for x and 3 for y. Comparisons of the same two stripes share their times: summed first.
  constexpr int M = 2 * N; static thread_local double A[M][M]; double z[M] = {}, b[M]; double err = 0, ws = 0;
  for (int it = 0; it < 4; it++) {
    memset(A, 0, sizeof A); memset(b, 0, sizeof b);
    for (int k = 0; k < K; k++) for (int q = 0; q < 6; q++) { const int i = 6 * k + q; const double u = q < 3 ? 1 : 2; A[i][i] += u * (q % 3 ? P1 : P0); if (k) { const double l = u * (q % 3 ? L1 : L0); A[i][i] += l; A[i - 6][i - 6] += l; A[i][i - 6] -= l; } }
    for (size_t i = 0; i < _seen.size();) {
      const double t0 = _seen[i].t0, t1 = _seen[i].t1; double f[K], G[6][6] = {}, h[6] = {}, p[6] = {}; const double o = (now - t0) / kStep, e = (now - t1) / kStep; for (int k = 0; k < K; k++) { f[K - 1 - k] = std::max(0., std::min(o, k + 1.) - std::max(e, double(k))); }
      for (int k = 0; k < K; k++) for (int q = 0; q < 6; q++) p[q] += f[k] * z[6 * k + q];
      for (; i < _seen.size() && _seen[i].t0 == t0 && _seen[i].t1 == t1; i++) { const auto &s = _seen[i]; const double g[3] = {1, s.x, s.y}; double w = 1;
        if (it) { const double rx = s.dx - p[0] - s.x * p[1] - s.y * p[2], ry = s.dy - p[3] - s.x * p[4] - s.y * p[5], e2 = (s.wx * rx * rx + 2 * s.wxy * rx * ry + s.wy * ry * ry) / (s.wx + .25 * s.wy + 1e-9), sg = 1.5 * (it == 1 ? 3 : it == 2 ? 1.5 : 1); w = 1 / (1 + std::max(0., e2) / sg / sg); if (it == 3) err += std::min(10., std::sqrt(std::max(0., e2))) * (s.wx + s.wy), ws += s.wx + s.wy; }
        for (int u = 0; u < 3; u++) { h[u] += w * g[u] * (s.wx * s.dx + s.wxy * s.dy); h[u + 3] += w * g[u] * (s.wxy * s.dx + s.wy * s.dy); for (int v = 0; v < 3; v++) { const double c = w * g[u] * g[v]; G[u][v] += c * s.wx; G[u + 3][v] += c * s.wxy; G[u][v + 3] += c * s.wxy; G[u + 3][v + 3] += c * s.wy; } } }
      for (int k = 0; k < K; k++) if (f[k] > 0) for (int q = 0; q < 6; q++) { b[6 * k + q] += f[k] * h[q]; for (int l = 0; l <= k; l++) if (f[l] > 0) for (int v = 0; v < 6; v++) A[6 * k + q][6 * l + v] += f[k] * f[l] * G[q][v]; }
    }
    for (int i = 0; i < M; i++) for (int j = 0; j <= i; j++) { double s = A[i][j]; for (int k = 0; k < j; k++) s -= A[i][k] * A[j][k]; A[i][j] = i == j ? std::sqrt(std::max(1e-9, s)) : s / A[j][j]; }
    for (int i = 0; i < M; i++) { double s = b[i]; for (int k = 0; k < i; k++) s -= A[i][k] * z[k]; z[i] = s / A[i][i]; }
    for (int i = M - 1; i >= 0; i--) { double s = z[i]; for (int k = i + 1; k < M; k++) s -= A[k][i] * z[k]; z[i] = s / A[i][i]; }
  }
  for (int k = 0; k < K; k++) for (int q = 0; q < 6; q++) _v[q / 3][q % 3][k] = float(z[6 * k + q]);
  // A camera at rest: what is left is the comparisons' own error (2-5 px over all the steps) and would only make the picture tremble.
  { float far = 0; for (int c = 0; c < 9; c++) { float px = 0, py = 0; const float x = float(c % 3 - 1), y = float(c / 3 - 1); for (int k = K - 1; k >= 0; k--) { px += _v[0][0][k] + x * _v[0][1][k] + y * _v[0][2][k]; py += _v[1][0][k] + x * _v[1][1][k] + y * _v[1][2][k]; far = std::max(far, std::hypot(px, 2 * py)); } }
    const float f = std::clamp((far - 4) / 4, 0.f, 1.f); if (f < 1) for (auto &a : _v) for (auto &b : a) for (auto &v : b) v *= f; }
  fit = ws > 0 ? err / ws : 0; speed = std::hypot(_v[0][0][K - 1], 2 * _v[1][0][K - 1]);
}
bool Flow::render(uint32_t *out) {
  _far = 0;
#ifdef FLOW_TEST
  { std::lock_guard l(_m); for (int o : late) _free.push_back(o); late.clear(); } struct Pair { int slot, g; std::vector<int> at; }; std::vector<Pair> pairs;
#endif
  std::vector<New> nw; { std::lock_guard l(_m); if (_new.empty() || !_made) return false; nw.swap(_new); }
  std::sort(nw.begin(), nw.end(), [](auto &a, auto &b) { return a.t < b.t; });
  for (size_t i = 0; i < nw.size();) {
    size_t j = i + 1; while (j < nw.size() && nw[j].y == nw[j - 1].y + 2 && nw[j].t - nw[j - 1].t < 90) j++;
    std::vector<int> g, s; for (size_t k = i; k < j; k++) g.push_back(nw[k].y / 2), s.push_back(nw[k].slot);
    TICK(4); if (move) compare(g, s); TICK(0);
#ifdef FLOW_TEST
    if (j - i > 5) pairs.push_back({s[s.size() / 2], g[g.size() / 2], std::vector<int>(_at.begin() + std::max(0, g[0] - 20), _at.begin() + std::min(H / 2, g.back() + 21))}), pairs.back().at.push_back(std::max(0, g[0] - 20));
#endif
    std::vector<int> old, fresh; for (size_t k = 0; k < g.size(); k++) { int &a = _at[size_t(g[k])]; if (_row[size_t(a)].t > _row[size_t(s[k])].t) { old.push_back(s[k]); continue; }
      Row &n = _row[size_t(s[k])]; const Row &o = _row[size_t(a)]; float dx, dy; shift(o.t, n.t, 0, (g[k] - H / 4) / float(H / 4), dx, dy); const int z = _old[size_t(g[k])]; const Row *like = n.odd == o.odd ? &o : z >= 0 && _row[size_t(z)].odd == n.odd ? &_row[size_t(z)] : nullptr; if (like && n.t - like->t < 12 * kStep && dx == 0 && dy == 0) calm(n.px, like->px, 8, 10);
      learn(n, o, move && (std::abs(dx) > 4 || std::abs(dy) > 1.5f));
      int &b = _old[size_t(g[k])]; if (b >= 0) old.push_back(b); b = a; a = s[k]; fresh.push_back(g[k]); }
    if (move) for (int q : fresh) clear(q);
    TICK(1); { std::lock_guard l(_m); 
#ifdef FLOW_TEST
      for (int o : old) late.push_back(o);
#else
      for (int o : old) _free.push_back(o);
#endif
    }
    i = j;
  }
  TICK(4); if (move) { solve(std::max(_now, nw.back().t)); } TICK(2);

#ifdef FLOW_TEST
  if (move && speed > 1.5) for (auto &p : pairs) { const int a0 = p.at.back(), na = int(p.at.size()) - 1; const Row &n = _row[size_t(p.slot)]; const float y = (p.g - H / 4) / float(H / 4);
    for (int c = 0; c < 24; c++) { const float x = (c + .5f) / 12 - 1; float bd = 9, bx = 0; const Row *b = nullptr; for (int k = 0; k < na; k++) { const Row &o = _row[size_t(p.at[size_t(k)])]; if (n.t - o.t > 8 * kStep || n.t - o.t < 5000) continue; float dx, dy; shift(o.t, n.t, x, y, dx, dy); const float e = std::abs(float(a0 + k) + .5f * float(o.odd) + dy - float(p.g) - .5f * float(n.odd)); if (e < bd) bd = e, bx = dx, b = &o; }
      if (!b || bd > 1) continue; const int m = int(std::lround(bx / 2)); if (c * 15 - m < 4 || c * 15 + 15 - m > HW - 4) continue; const Row &h = _row[size_t(p.at[size_t(p.g - a0)])]; double e = 0, he = 0; for (int i = c * 15; i < c * 15 + 15; i++) e += std::abs(int(n.lu[i]) - int(b->lu[i - m])), he += std::abs(int(n.lu[i]) - int(h.lu[i])); miss += e / 15; hold += he / 15; nmiss++; } }
#endif

  // Stripes, oldest first; for each column of blocks every row of the screen goes to the newest stripe that covers it.
  // The rows before the present ones too: they fill what a moving picture leaves open.
  auto slot = [&](const Run &r, int q) -> const Row & { return _row[size_t(r.old ? _old[size_t(q)] : _at[size_t(q)])]; };
  std::vector<Run> runs; for (int gen = move && speed > 1.5 ? 0 : 1; gen < 2; gen++) { const auto &m = gen ? _at : _old;
    for (int a = 0; a < H / 2;) { if (m[size_t(a)] < 0) { a++; continue; } const double t = _row[size_t(m[size_t(a)])].t; int b = a + 1; while (b < H / 2 && m[size_t(b)] >= 0 && std::abs(_row[size_t(m[size_t(b)])].t - _row[size_t(m[size_t(b - 1)])].t - 63.56) < 25) b++; if (gen || (_now - t < 6 * kStep && b - a >= SL)) runs.push_back({a, b, t, !gen}); a = b; } }
  if (move && speed > 1.5) std::erase_if(runs, [&](const Run &r) { return r.b - r.a < SL && _now - r.t > 1.2 * kStep; }); if (runs.empty()) return false;
  std::sort(runs.begin(), runs.end(), [](auto &a, auto &b) { return a.t < b.t; });
  const float SLK = 24.f; constexpr int SW = 24, SN = W / SW; const size_t nr = runs.size(); static thread_local std::vector<float> dx, dy; static thread_local std::vector<int16_t> who; dx.resize(nr * SN); dy.resize(nr * SN); who.assign(size_t(H) * SN, -1);
  const int FE = move && speed > 1.5 ? 6 : 0; static thread_local std::vector<int16_t> low; static thread_local std::vector<uint8_t> mix; low.assign(who.size(), 0); mix.assign(who.size(), 0);      // near a stripe's end: the one beneath, and how much of it, in 16ths
  std::vector<int> odd(nr); for (size_t i = 0; i < nr; i++) odd[i] = slot(runs[i], runs[i].a).odd;
  for (size_t i = 0; i < nr; i++) { const auto &r = runs[i]; const float y = ((r.a + r.b) / 2.f - H / 4) / float(H / 4); float x0 = 0, y0 = 0, x1 = 0, y1 = 0; if (move) shift(r.t, _now, -1, y, x0, y0), shift(r.t, _now, 1, y, x1, y1);      // even across the picture
    for (int c = 0; c < SN; c++) { const float u = (float(c) + .5f) / SN; float &a = dx[i * SN + size_t(c)], &b = dy[i * SN + size_t(c)]; a = x0 + u * (x1 - x0); b = y0 + u * (y1 - y0); if (std::abs(a) < .6f && std::abs(b) < .4f) a = b = 0;
      const float o = .5f * float(odd[i]) + b; const int ya = std::max(0, int(std::ceil(2 * (float(r.a) + o) - .75f))), yb = std::min(H - 1, int(std::floor(2 * (float(r.b - 1) + o) + .75f))); const float sx = float(c * SW) - a; if (sx < float(kEdge) - SLK || sx + SW > W - kEdge + SLK) { if (a != 0) continue; }      // the stripe ends here
      for (int k = ya; k <= yb; k++) { const size_t z = size_t(k * SN + c); const int d = std::min(r.a ? k - ya : 99, r.b < H / 2 ? yb - k : 99); if (FE && d < FE && who[z] >= 0) low[z] = who[z], mix[z] = uint8_t(8 - 8 * (2 * d + 1) / (2 * FE)); else mix[z] = 0; who[z] = int16_t(i); } } }
  // holes: from the last picture, moved on. good: this block is real
  if (_last.empty()) _last.assign(size_t(W) * H, 0xff000000u), _good.assign(size_t(H) * SN, 0);
  static thread_local std::vector<uint8_t> good; static thread_local std::vector<int32_t> from; good.assign(who.size(), uint8_t(4));      // how many pictures more it may be shown
  from.assign(who.size(), -1);
  if (move) { const bool use = _now - _tl < 5 * kStep; for (int y = 0; y < H; y++) for (int c = 0; c < SN; c++) { const size_t z = size_t(y * SN + c); if (who[z] >= 0) continue; good[z] = 0; if (!use) continue;
      float px, py; shift(_tl, _now, (float(c) + .5f) * 2 / SN - 1, float(y - H / 2) / float(H / 2), px, py); const int bx = int(std::lround(float(c * SW) - px)), by = int(std::lround(float(y) - 2 * py)); if (by < 0 || by >= H || bx < 0 || bx + SW > W) continue;
      const uint8_t left = std::min(_good[size_t(by * SN + bx / SW)], _good[size_t(by * SN + std::min(SN - 1, (bx + SW - 1) / SW))]); if (!left) continue; good[z] = uint8_t(left - 1); from[z] = by * W + bx; } }
  for (int y = 0; y < H; y++) for (int c = 0; c < SN;) {
      if (who[size_t(y * SN + c)] < 0) { c++; continue; }
      const size_t i = size_t(who[size_t(y * SN + c)]); const float mx = dx[i * SN + size_t(c)], my = dy[i * SN + size_t(c)]; int e = c + 1; while (e < SN && size_t(who[size_t(y * SN + e)]) == i && mix[size_t(y * SN + e)] == mix[size_t(y * SN + c)] && low[size_t(y * SN + e)] == low[size_t(y * SN + c)] && std::abs(dx[i * SN + size_t(e)] - mx) < .06f && std::abs(dy[i * SN + size_t(e)] - my) < .03f) e++;      // as much as moves together
      const int n = (e - c) * SW; const auto &r = runs[i]; const float p = std::clamp(.5f * float(y) - .5f * float(odd[i]) - my, float(r.a), float(r.b - 1)); const int q = std::min(int(p), r.b - 1), q1 = std::min(q + 1, r.b - 1); const int fy = int((p - float(q)) * 16 + .5f);
      const float sx = float(c * SW) - mx; const int bx = int(std::floor(sx)), fx = int((sx - float(bx)) * 16); const Row &A = slot(r, q), &B = slot(r, q1); uint32_t *o = out + size_t(y) * W + c * SW;
      if ((bx >= kEdge && bx + n <= W - kEdge) || (!fx && bx == c * SW)) {
        const uint8_t *__restrict a = reinterpret_cast<const uint8_t *>(A.px + bx), *__restrict b = reinterpret_cast<const uint8_t *>(B.px + bx); uint8_t *__restrict d = reinterpret_cast<uint8_t *>(o);
        if (!fx && !fy) memcpy(d, a, size_t(n) * 4);
        else if (!fx) { const uint8_t u = uint8_t(16 - fy), v = uint8_t(fy); for (int k = 0; k < n * 4; k++) d[k] = uint8_t(uint16_t(a[k] * u + b[k] * v + 8) >> 4); }
        else if (!fy) { const uint8_t u = uint8_t(16 - fx), v = uint8_t(fx); for (int k = 0; k < n * 4; k++) d[k] = uint8_t(uint16_t(a[k] * u + a[k + 4] * v + 8) >> 4); }
        else { const uint16_t wa = uint16_t((16 - fx) * (16 - fy)), wb = uint16_t(fx * (16 - fy)), wc = uint16_t((16 - fx) * fy), wd = uint16_t(fx * fy); for (int k = 0; k < n * 4; k++) d[k] = uint8_t(uint16_t(a[k] * wa + a[k + 4] * wb + b[k] * wc + b[k + 4] * wd + 128) >> 8); }
      } else for (int k = 0; k < n; k++) o[k] = A.px[std::clamp(bx + k, kEdge, W - kEdge - 1)];      // just beyond the edge
      if (const int m = mix[size_t(y * SN + c)]; m) { const size_t z = size_t(low[size_t(y * SN + c)]); const auto &r2 = runs[z];
        for (int h = c; h < e; h++) { const float p2 = std::clamp(.5f * float(y) - .5f * float(odd[z]) - dy[z * SN + size_t(h)], float(r2.a), float(r2.b - 1)); const int q2 = int(p2), q3 = std::min(q2 + 1, r2.b - 1), v = int((p2 - float(q2)) * 16 + .5f); const int b2 = std::clamp(int(std::lround(float(h * SW) - dx[z * SN + size_t(h)])), 0, W - SW);
          const uint8_t *__restrict a = reinterpret_cast<const uint8_t *>(slot(r2, q2).px + b2), *__restrict b = reinterpret_cast<const uint8_t *>(slot(r2, q3).px + b2); uint8_t *__restrict d = reinterpret_cast<uint8_t *>(out + size_t(y) * W + h * SW); const uint16_t wd = uint16_t(16 * (16 - m)), wa = uint16_t(m * (16 - v)), wb = uint16_t(m * v); for (int k = 0; k < SW * 4; k++) d[k] = uint8_t(uint16_t(d[k] * wd + a[k] * wa + b[k] * wb + 128) >> 8); } }
      c = e;
    }
  // Holes: from the last picture where that goes on from the rows above and below; else from the row above over to the one below
  auto off = [&](int y, int c, int o) { const int32_t f = from[size_t(y * SN + c)]; if (f < 0) return 999; const uint8_t *a = reinterpret_cast<const uint8_t *>(_last.data() + f), *b = reinterpret_cast<const uint8_t *>(out + size_t(o) * W + c * SW); int s = 0; for (int k = 0; k < SW * 4; k += 4) s += std::abs(int(a[k + 1]) - int(b[k + 1])); return s / SW; };
  for (int c = 0; c < SN; c++) { int l = -1; for (int y = 0; y < H; y++) { if (who[size_t(y * SN + c)] >= 0) { l = y; continue; } int e = y; while (e < H && who[size_t(e * SN + c)] < 0) e++; const uint8_t *a = reinterpret_cast<const uint8_t *>(out + size_t(l < 0 ? std::min(e, H - 1) : l) * W + c * SW), *b = reinterpret_cast<const uint8_t *>(out + size_t(e < H ? e : std::max(l, 0)) * W + c * SW);
      if (const int T = 14; (l < 0 || off(y, c, l) < T) && (e >= H || off(e - 1, c, e) < T) && (l >= 0 || e < H)) { for (int k = y; k < e; k++) { const int32_t f = from[size_t(k * SN + c)]; if (f >= 0) memcpy(out + size_t(k) * W + c * SW, _last.data() + f, SW * 4); else { good[size_t(k * SN + c)] = 0; memcpy(out + size_t(k) * W + c * SW, out + size_t(k > y ? k - 1 : std::max(l, 0)) * W + c * SW, SW * 4); } } y = e - 1; continue; }
      for (int k = y; k < e; k++) good[size_t(k * SN + c)] = 0;
      uint8_t fa[SW * 4], fb[SW * 4]; auto soft = [&](const uint8_t *q, uint8_t *to) { const int lo = -std::min(4, c * SW), hi = std::min(4, W - (c + 1) * SW); for (int h = 0; h < 4; h++) { int sum = 0; for (int k = -4; k <= 3; k++) sum += q[4 * std::clamp(k, lo, SW - 1 + hi) + h]; for (int k = 0; k < SW; k++) { sum += q[4 * std::min(k + 4, SW - 1 + hi) + h]; to[4 * k + h] = uint8_t(sum / 9); sum -= q[4 * std::max(k - 4, lo) + h]; } } }; soft(a, fa); soft(b, fb);      // one row stretched over many: without its noise
      for (int k = y; k < e; k++) { const int m = 16 * (k - l) / (e - l); uint8_t *d = reinterpret_cast<uint8_t *>(out + size_t(k) * W + c * SW); for (int q = 0; q < SW * 4; q++) d[q] = uint8_t((fa[q] * (16 - m) + fb[q] * m + 8) >> 4); } y = e - 1; } }
  if (move) { memcpy(_last.data(), out, size_t(W) * H * 4); _good.swap(good); _tl = _now; }
  // Writing: from its own place, never moved along
  if (move) for (int g = 0; g < H / 2; g++) { const Row &r = _row[size_t(_at[size_t(g)])]; if (!r.any) continue; for (int i = 0; i < HW; i++) if (r.fix[i] >= 128) for (int y = 2 * g; y < 2 * g + 2; y++) memcpy(out + size_t(y) * W + 2 * i, r.raw + 2 * i, 8); }
  TICK(3); return true;
}
