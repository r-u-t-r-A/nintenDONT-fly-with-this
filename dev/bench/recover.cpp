// Artificial NTSC over FM through the receiver's lock and drawing: steady, then noise for a while, then the camera again, somewhere else.
// g++ -std=c++20 -O3 -march=native -fno-math-errno -Iswrx/src -I<dsp> dev/bench/recover.cpp build/obj/{stitch,direct,flow,...}.o
#include <cstdio>
#include <cstdlib>
#include <random>
#include "direct.h"
#include "stitch.h"
constexpr double PI = 3.14159265358979, P = 63.5555556, FS = 20.1;
struct Cam { double t0 = 0; int l0 = 0; };              // a line begins at t0; it is line l0 of the frame
static float video(const Cam &c, double t) {            // volts-ish: sync 0, blank .3, white 1
  const double u = (t - c.t0) / P; const int64_t n = int64_t(std::floor(u)); const double x = (u - double(n)) * P; const int l = int(((n + c.l0) % 525 + 525) % 525);
  // field 1: broad pulses in lines 3-5 with equalizing around; field 2 the same half a line on
  const double h = (l * P + x); auto half = [&](double from) { const double d = h - from; if (d < 0 || d >= 9 * P) return -1.f; const int i = int(d / (P / 2)); const double y = d - i * P / 2; return i >= 6 && i < 12 ? (y < P / 2 - 4.7 ? 0.f : .3f) : (y < 2.3 ? 0.f : .3f); };
  for (double from : {0., 262.5 * P}) { const float v = half(from); if (v >= 0) return v; }
  if (x < 4.7) return 0; if (x < 10.5 || x > 62) return .3f; const double row = l > 262 ? l - 262.5 : l; if (row < 20) return .3f;
  return .35f + .5f * float(int(row / 24) % 2) * float((x - 10) / 52) + .1f;
}
#ifdef OLD      // the version before: dev/src-20261231-early
#define LOST(s) false
#define NEWER false
#else
#define LOST(s) (s).lost()
#define NEWER true
#endif
int main(int argc, char **argv) {
  std::mt19937 rng(5); std::normal_distribution<float> gg; std::vector<float> nt(1 << 20); for (float &v : nt) v = gg(rng); size_t ni = 0; auto g = [&](std::mt19937 &) { return nt[ni++ * 7 & 0xFFFFF]; }; std::uniform_real_distribution<double> U;
  for (double snr : {argc > 1 ? atof(argv[1]) : 40.}) for (double lossms : {100., 1000.}) for (int jump : {0, 1}) {
    double sum = 0, worst = 0; int bad = 0; const int runs = getenv("DBG") ? 1 : 6;
    for (int run = 0; run < runs; run++) {
      Stitcher s; Direct d; s.set_fast(true); s.set_dense(true); s.reset(); Cam cam{U(rng) * P, int(U(rng) * 525)}; double t = 1e6, tl = 0, back = -1, locked = 0; bool lost = false, done = false; double phase = 0; int goodf = 0;
      const float amp = 900, nz = float(amp / std::sqrt(2.) * std::pow(10, -snr / 20)); int phasecheck = 0; 
      for (int step = 0; step < 200000 && !done; step++) {
        const auto k = s.clock(); double start = t, us = 1290; double rec_end;
        // one recording: as Chip::long_stream would, in pieces of 27500 samples that overlap
        const Chip::Span f = k.ok && (NEWER || d.top >= 0) ? d.field(k, t + 300) : Chip::Span{-1, 740}; start = f.start >= 0 ? f.start : t + 300; us = std::min(f.us, 15400.); if (!k.ok) us = 740; rec_end = start + us;
        const double FS = k.ok ? ::FS : 20.;      // the first search gets them evened out
        for (double b = start; b + 200 < rec_end && !done;) {
          const int n = int(std::min(27500., (rec_end - b) * FS)); Piece p; p.t = std::floor(b); p.x.resize(size_t(n));
          const bool off = lost && p.t < tl + lossms * 1e3;
          if (lost && !off && back < 0) { back = tl + lossms * 1e3; if (jump) cam = Cam{p.t + U(rng) * P, int(U(rng) * 525)}; }
          for (int i = 0; i < n; i++) { phase += 2 * PI / FS * (off ? 0 : 4. * (video(cam, b + i / FS) - .5)); if (!(i & 1023)) phase = std::fmod(phase, 2 * PI); if (ni > (size_t(1) << 40)) ni = 0; const float A = off ? 0.f : amp; p.x[size_t(i)] = cf(A * float(std::cos(phase)) + nz * g(rng), A * float(std::sin(phase)) + nz * g(rng)); }
          if (!k.ok) { Piece q = p; const Sync y = Stitcher::prep(q, 0, 1); s.put(q, y, 0); }
          else { const auto ck = s.clock(); Direct::Work w; Sync y; const bool ok = d.measure(p, FS, 0, ck, w, y); 
#ifdef OLD
            const bool on = s.track(p.t, y); if (ok && on) d.draw(p, FS, ck, w); }
#else
            const auto r = s.track(p.t, y); if (r >= Stitcher::Back) d.check(r == Stitcher::Moved); if (ok && r != Stitcher::Miss) d.draw(p, FS, ck, w); }
#endif
          b += n / FS; if (b + 200 < rec_end) b -= 1400 / FS;
          // right? the frame line the receiver takes for the top against the camera's: line 0 of the frame carries the vertical sync's beginning
          const auto c = s.clock(); if (!c.ok || d.top < 0) { goodf = 0; if (getenv("DBG") && step % 20 == 0) printf("  t %.0f ok %d P %.4f top %d\n", p.t, c.ok, c.P, d.top.load()); if (!lost && p.t > 3e6) { bad += 100; done = true; } else if (lost && back >= 0 && p.t > back + 4e6) { bad++; done = true; } continue; } const double e = (c.T0 - cam.t0) / P; const int64_t n0 = llround(e); const double hor = std::abs(e - double(n0)) * P; const int li = int((((c.N0 - n0 - cam.l0) % 525) + 525) % 525);
          const int off2 = ((d.top - li) % 525 + 525) % 525; const bool ver = off2 <= 4 || off2 >= 521; const bool good = !off && hor < 1 && ver && !LOST(s);
          if (good) goodf++; else goodf = 0;
          if (!lost && goodf > 200) { lost = true; tl = p.t; locked = tl; goodf = 0; }
          else if (lost && back >= 0 && goodf == 12) { const double ms = (p.t - back) * 1e-3 - 12 * 1.3; sum += ms; worst = std::max(worst, ms); done = true; }
          else if (lost && back >= 0 && p.t > back + 4e6) { bad++; done = true; }
          if (!lost && p.t > 3e6) { bad += 100; done = true; if (getenv("DBG")) printf("  never steady: locked %d P %.4f top %d good %d\n", c.ok, c.P, d.top.load(), goodf); }
          if (getenv("DBG") && step % 20 == 0) printf("  t %.0f ok %d hor %.2f li %d top %d off %d goodf %d n %d search %d\n", p.t, c.ok, hor, li, d.top.load(), off2, goodf, n, 0);
          phasecheck = off2;
        }
        t = rec_end + 550;
      }
      (void)phasecheck; (void)locked;
    }
    printf("signal %2.0f dB, loss %4.0f ms, camera %s: back after %4.0f ms, worst %4.0f, not within 4 s: %d of %d\n", snr, lossms, jump ? "elsewhere" : "in place ", runs > bad % 100 ? sum / (runs - bad % 100) : 0, worst, bad, runs); fflush(stdout);
  }
}
