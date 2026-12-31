// flowbench ROWS [OUT [FROM COUNT STEP]]: a recording of rows (SWRX_ROWS) shown at 60 pictures a second with and without motion compensation.
// Error: each newly received row against what was on the screen there just before.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <vector>
#include "../src/flow.h"
int main(int c, char **v) {
  FILE *f = fopen(v[1], "rb"); constexpr int W = 720, H = 480; const size_t R = 12 + W * 3; std::vector<uint8_t> b; fseek(f, 0, SEEK_END); b.resize(size_t(ftell(f)) / R * R); rewind(f); if (fread(b.data(), 1, b.size(), f) != b.size()) return 1;
  struct Rw { double t; int y; const uint8_t *p; }; std::vector<Rw> r; for (size_t i = 0; i < b.size(); i += R) { Rw q; memcpy(&q.t, &b[i], 8); int y; memcpy(&y, &b[i + 8], 4); q.y = y; q.p = &b[i + 12]; r.push_back(q); } std::stable_sort(r.begin(), r.end(), [](auto &a, auto &b) { return a.t < b.t; });
  Flow A, B; B.move = false; std::vector<uint32_t> pa(W * H), pb(W * H), px(W); double ms = 0; const int from = c > 3 ? atoi(v[3]) : 0, cnt = c > 4 ? atoi(v[4]) : 0, step = c > 5 ? atoi(v[5]) : 1; FILE *o = c > 2 ? fopen(v[2], "wb") : nullptr;
  size_t k = 0; int n = 0; double sa = 0, sb = 0, ha = 0, hb = 0; int hn = 0, sn = 0; const bool all = c > 6;
  for (double T = r[0].t + 16683; k < r.size(); T += 16683, n++) {
    double ea = 0, eb = 0; int en = 0;
    for (; k < r.size() && r[k].t < T; k++) { for (int i = 0; i < W; i++) px[size_t(i)] = r[k].p[3 * i] | r[k].p[3 * i + 1] << 8 | r[k].p[3 * i + 2] << 16 | 0xff000000u; for (int i = 0; i < W; i += 2) { const int g = r[k].p[3 * i + 1]; ea += std::abs(int(pa[size_t(r[k].y * W + i)] >> 8 & 255) - g); eb += std::abs(int(pb[size_t(r[k].y * W + i)] >> 8 & 255) - g); en++; } A.put(r[k].y, r[k].t, px.data()); B.put(r[k].y, r[k].t, px.data()); }
    const auto t0 = std::chrono::steady_clock::now(); A.render(pa.data()); ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); if (!getenv("ONLY")) B.render(pb.data());
    if (n > 30 && en) { ea /= en; eb /= en; sa += ea; sb += eb; sn++; if (eb > 9) ha += ea, hb += eb, hn++; if (all) printf("%d hold %.1f moved %.1f speed %.1f fit %.2f n %d\n", n, eb, ea, A.speed, A.fit, A.found); }
    if (o && n >= from && n < from + cnt * step && (n - from) % step == 0) { fwrite(pb.data(), 4, W * H, o); fwrite(pa.data(), 4, W * H, o); }
  }
  printf("%d pictures, %.2f ms each; error held %.2f, moved %.2f; in the %d with motion: held %.2f, moved %.2f\n", n, ms / n, sb / sn, sa / sn, hn, hb / std::max(1, hn), ha / std::max(1, hn)); if (o) fclose(o);
#ifdef FLOW_TEST
  printf("older rows against new ones, same moment: unmoved %.2f, moved %.2f\n", A.hold / double(A.nmiss), A.miss / double(A.nmiss));
#endif

}
