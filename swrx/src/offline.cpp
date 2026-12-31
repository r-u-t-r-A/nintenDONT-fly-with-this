// offline PREFIX OUT [comb smooth colour fields] : grab.py's pieces through the stitcher and fpvDROID's decoder -> OUT-<n>.ppm
#include <cstdio>
#include <cstdlib>
#include <string>
#include "stitch.h"
#include "video.h"
extern double g_fc, g_k;
int main(int c, char **v) {
  const std::string p = v[1], o = v[2]; auto opt = [&](int i, int d) { return c > i ? atoi(v[i]) : d; };
  FILE *f = fopen((p + ".u32").c_str(), "rb"), *g = fopen((p + ".npt").c_str(), "rb"); uint32_t t[2], last = 0; double T = 0; bool first = true;
  if (getenv("FC")) g_fc = atof(getenv("FC")); if (getenv("GK")) g_k = atof(getenv("GK")); Stitcher s; int n = 0, placed = 0, lockat = -1; double t0 = now_s(), tw = 0; Piece q; std::vector<uint32_t> w32(20000);
  const double sh = getenv("SHIFT") ? atof(getenv("SHIFT")) : 0; if (opt(5, 1) == 0) s.set_colour(false); if (getenv("FAST")) s.set_fast(true);
  if (!g) { f = fopen(p.c_str(), "rb"); uint32_t m; while (fread(&q.t, 8, 1, f) == 1 && fread(&m, 4, 1, f) == 1) { q.x.resize(m); if (fread(q.x.data(), 8, m, f) != m) break; n++; placed += s.add(q, sh); if (n % 40 == 0) printf("burst %.3f\n", s.burst()); if (s.locked() && lockat < 0) lockat = n; } }
  else while (fread(w32.data(), 4, 20000, f) == 20000 && fread(t, 4, 2, g) == 2) {
    if (!first) T += uint32_t(t[0] - last); first = false; last = t[0]; q.x.resize(10000); for (int i = 0; i < 10000; i++) q.x[i] = cf((int16_t(w32[2 * i]) >> 4) * 16.f + 22, (int16_t(w32[2 * i] >> 16) >> 4) * 16.f + 36); q.t = T; n++; placed += s.add(q, 0);
    if (s.locked() && lockat < 0) lockat = n;
  }
  printf("%d pieces, locked at %d, placed %d, coverage %.3f, refresh %.1f s, line %.5f us, %.2f ms a piece\n", n, lockat, placed, s.coverage(), s.refresh_s(), s.line_us(), (now_s() - t0) / n * 1e3);
  kp::DecoderOpts d; d.colour = opt(5, 1); d.fields = opt(6, 1); kp::PictureOpts po; po.comb = opt(3, 0); po.smooth_lines = opt(4, 1);
  std::vector<uint8_t> px; int w = 0, h = 0, frames = 0;
  kp::FrontEnd fe(20e6, sh * 1e6, [&](const kp::Frame &fr) { if (!fr.finished()) return; w = fr.width; h = fr.height; px.assign(fr.data, fr.data + w * h * 4); frames++; }, d, po);
  std::vector<cf> b(4096); size_t at = 0; const int R = 12;
  for (int r = 0; r < R; r++) { t0 = now_s(); for (size_t i = 0; i < s.frame_len(); i += b.size()) { const size_t m = std::min(b.size(), s.frame_len() - i); s.copy(at, b.data(), m); at += m; fe.feed(b.data(), m); } tw = now_s() - t0; }
  auto st = fe.stats(); printf("decoder: %s lock %.2f colour %d burst_err %.2f frames %d; %.1f ms per video frame of 33 ms\n", st.std_name, st.lock_recent, st.colour, st.burst_err, frames, tw * 1e3);
  if (w) { f = fopen((o + ".ppm").c_str(), "wb"); fprintf(f, "P6\n%d %d\n255\n", w, h); for (int i = 0; i < w * h; i++) fwrite(&px[i * 4], 1, 3, f); fclose(f); }
}
