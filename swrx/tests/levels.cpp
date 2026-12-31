// levels IFACE MHZ: level of every capture. Fixed gain, antennas in turn; then the live program's gain rule on antenna 0.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include "chip.h"
int main(int c, char **v) {
  if (c < 3) return 1; Chip ch(v[1]); ch.prepare(); if (!ch.tune(atoi(v[2]))) return 1; int bad = 0;
  auto get = [&](int core, int cut, Piece &p) { try { ch.capture(core, 20000 / (ch.rate() > 1.003 ? 1.05 : 1), cut, -1, p); } catch (const std::exception &e) { printf("! %s\n", e.what()); if (++bad > 20) _exit(1); usleep(20000); return -1.; } double s = 0; for (auto z : p.x) s += std::norm(z); return std::sqrt(s / p.x.size()); };
  Piece p; for (int cut = 0; cut <= 9; cut++) for (int k = 0; k < 2; k++) { double r = 0, cl = 0; for (int i = 0; i < 8; i++) { r += get(k, cut, p) / 8; cl += p.clipped / 8; } printf("S %d %d %.0f %.4f\n", k, cut, r, cl); }
  double t0 = now_s(); while (now_s() - t0 < 20) for (int k = 0; k < 2; k++) { const double r = get(k, 5, p); double lo = 1e9, hi = 0; for (size_t i = 0; i + 1000 <= p.x.size(); i += 1000) { double s = 0; for (int j = 0; j < 1000; j++) s += std::norm(p.x[i + j]); s = std::sqrt(s / 1000); lo = std::min(lo, s); hi = std::max(hi, s); } printf("F %.4f %d %.0f %.0f %.0f %.4f\n", now_s() - t0, k, r, lo, hi, p.clipped); }
  t0 = now_s(); int cut = 0, calm = 0; while (now_s() - t0 < 12) { const double r = get(0, cut, p); printf("A %.4f %d %.0f %.4f\n", now_s() - t0, cut, r, p.clipped); if (p.clipped > .003 && cut < 9) cut++, calm = 0; else if (cut && r < 420) { if (++calm > 10) cut--, calm = 0; } else calm = 0; }
  ch.tune(0); fflush(nullptr); _exit(0);
}
