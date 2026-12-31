// Test: SWRX_FADE="ms[,jump]": every 5 s the signal is replaced by noise for so long; jump: the lock's memory is then moved to a random
// place, as if the camera had been switched off and on. SWRX_FADE also logs how long the picture takes to come back.
#pragma once
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
struct Fade {
  double ms = 0; bool jump = false; std::atomic<int64_t> turn{-1};
  Fade() { if (const char *e = getenv("SWRX_FADE")) { int j = 0; sscanf(e, "%lf,%d", &ms, &j); jump = j; } }
  static constexpr double kEvery = 5e6;
  bool on() const { return ms > 0; }
  double phase(double t) const { return std::fmod(t, kEvery) * 1e-3; }            // ms since the last loss began
  bool lost(double t) const { return on() && phase(t) < ms; }
  bool over(double t) { if (!on() || lost(t)) return false; const int64_t n = int64_t(t / kEvery); int64_t w = turn; return w != n && turn.compare_exchange_strong(w, n) && w >= 0; }   // true once after each loss
};
inline Fade g_fade;
