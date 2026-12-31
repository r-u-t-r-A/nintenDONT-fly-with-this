// planlog IFACE MHZ SECONDS: runs planned captures without decoder or page and says where time and lines go. Needs root.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <unistd.h>
#include "worker.h"
int main(int c, char **v) {
  Chip ch(v[1]); ch.prepare(); const int mhz = atoi(v[2]); if (c > 4) ch.slow = atoi(v[4]); if (!ch.tune(mhz)) return puts("no lock"), 1;
  const double shift = c > 5 ? atof(v[5]) : 0; Stitcher st; st.set_fast(getenv("FAST")); StitchWorker wk(st); Piece p; int cut = 3; double cyc = 5600; std::vector<double> late, wait, took, ref; std::map<int, int> placed, first; int n = 0; const double end = now_s() + atof(v[3]); double t_lock = 0;
  while (now_s() < end) {
    double when = -1, l = 0; int cnt = 10000; const double a = now_s();
    if (st.locked()) { if (!t_lock) t_lock = a; cnt = st.piece_samples(); when = st.plan(ch.earliest(), cyc); const double w = when - ch.earliest() - 300; if (w > 0) usleep(useconds_t(w)); }
    const double b = now_s(), gap = when >= 0 ? std::max(0.0, when - ch.earliest()) : 0; ch.capture(0, cnt, cut, when, p, &l); const double e = now_s(); cyc += .02 * ((e - b) * 1e6 - gap - cyc);
    wk.push(std::move(p), shift); if (when >= 0) { n++; late.push_back(l); wait.push_back((b - a) * 1e3); took.push_back((e - b) * 1e3); placed[st.last_placed()]++; if (n % 20 == 0) ref.push_back(st.refresh_s()); }
  }
  auto q50 = [](std::vector<double> x) { std::sort(x.begin(), x.end()); return x[x.size() / 2]; };
  auto q = [](std::vector<double> x, double f) { std::sort(x.begin(), x.end()); return x.empty() ? 0 : x[size_t(f * (x.size() - 1))]; };
  printf("%d planned, %.0f a second; late us 10/50/90/99 %%: %.0f %.0f %.0f %.0f; wait ms 50/90: %.2f %.2f; capture+read ms 50/90: %.2f %.2f; refresh s 50/90: %.2f %.2f\n", n, n / (now_s() - t_lock), q(late, .1), q(late, .5), q(late, .9), q(late, .99), q(wait, .5), q(wait, .9), q(took, .5), q(took, .9), q(ref, .5), q(ref, .9));
  { std::vector<double> d; Piece q; ch.capture(0, 20400, cut, -1, q); for (int i = 0; i < 40; i++) { const double a = now_s(); st.add(q, shift); d.push_back((now_s() - a) * 1e3); } printf("stitch ms %.2f, burst %.3f\n", q50(d), st.burst()); }
  printf("lines stored per piece:"); for (auto &[k, m] : placed) printf(" %d:%d", k, m); puts(""); st.print_stale();
}
