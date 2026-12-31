// dump IFACE MHZ PIECES OUT: planned pieces to a file, as the live receiver takes them. Record: f64 t, u32 n, n x (I, Q) float.
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include "worker.h"
int main(int c, char **v) {
  Chip ch(v[1]); ch.prepare(); if (c < 5 || !ch.tune(atoi(v[2]))) return 1;
  const double shift = 3; Stitcher st; StitchWorker wk(st); std::vector<Piece> all; int cut = 0, bad = 0; const int N = atoi(v[3]); const double end = now_s() + 25;
  while (int(all.size()) < N && now_s() < end) {
    Piece p; double when = -1; int n = 10000; if (st.locked()) { n = st.piece_samples(); when = st.plan(ch.earliest(), 7600); const double w = when - ch.earliest() - 300; if (w > 0) usleep(useconds_t(w)); }
    try { ch.capture(0, n, cut, when, p); } catch (const std::exception &e) { printf("%s\n", e.what()); if (++bad > 20) return 1; usleep(20000); continue; } if (p.clipped > .003 && cut < 9) cut++; if (when >= 0) all.push_back(p); wk.push(std::move(p), shift);
  }
  FILE *f = fopen(v[4], "wb"); for (auto &p : all) { const uint32_t n = uint32_t(p.x.size()); fwrite(&p.t, 8, 1, f); fwrite(&n, 4, 1, f); fwrite(p.x.data(), 8, n, f); } fclose(f); printf("%zu pieces, gain cut %d, refresh %.2f\n", all.size(), cut, st.refresh_s()); ch.tune(0); _exit(0);
}
