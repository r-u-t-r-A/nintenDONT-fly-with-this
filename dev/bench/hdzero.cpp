// HDZero in the app (src/hd.cpp) against a stand-in for the chip, in real time, and the gain's rule against a made-up amplifier.
#include <cstdio>
#include <cmath>
#include "hd.h"
#include "../hdzero/rx/fake.h"
#include "../hdzero/rx/synth.h"
int main() {
  int bad = 0; const auto check = [&](bool ok, const char *what) { printf("%-5s %s\n", ok ? "ok" : "FAIL", what); bad += !ok; };
  // the rule: an amplifier of 3 dB a step, a converter that limits at 1000, signals over 50 dB. It must settle in the good range, soon, and stay.
  for (double db = -12; db <= 42; db += 4) {
    Hd::Agc g; int cut = 9, last = 0; const auto level = [&](int c, int i) { return std::min(1000., 90 * std::pow(10, (db - 3 * c) / 20) * (1 + .1 * std::sin(i * 1.7))); };
    for (int i = 0; i < 200; i++) if (const int s = g.step(level(cut, i), cut, 18)) cut += s, last = i;
    const double l = level(cut, 0); char t[99]; snprintf(t, sizeof t, "gain: %+3.0f dB -> %d steps off, level %4.0f, settled after %d readings", db, cut, l, last); check(last < 30 && ((l > 50 && l < 145) || cut == 0 || cut == 18), t);
  }
  rx::SynthSpec s; s.frames = 84; s.snr_db = 24; s.level = 85; s.damage = false; s.ppm = 520; const double ratio = 1.47265625; s.rate = 40e6 * std::floor(ratio * 16384) / 16384 * 32 / 76;
  rx::Synth syn = rx::make_synth(s); syn.cells = {}; syn.carrier = {}; auto dev = std::make_unique<rx::FakeDev>(syn.data, syn.true_rate, ratio, rx::FakeSpec{}); rx::FakeDev *d = dev.get();
  std::atomic<int> n{0}; { Hd hd(std::move(dev), [&](Hd::Px &) { n++; }, .01); d->begin();
    hd.watch(5658, -1); const int from = n; bool lock = false; double evm = 0, left0 = d->left(); while (d->left() > .25) { static bool again = true; if (again && d->left() < .9) { again = false; hd.stop(); hd.watch(5658, -1); } const auto t = hd.tick(-1); lock |= t.lock; if (t.evm) evm = t.evm; std::this_thread::sleep_for(std::chrono::milliseconds(40)); }
    const double f = (n - from) / (left0 - d->left() - .12); printf("      %d pictures, %.1f a second, evm %.1f dB, %.2f s from the command to the threads\n", n - from, f, evm, double(s.frames) / 60 - left0);
    check(lock && f > 45, "pictures come, locked"); std::vector<std::complex<float>> x; double r = 0; check(hd.samples(x, r) && x.size() > 8000 && std::abs(r - 24.81) < .1, "samples for the spectrum");
    check(hd.tick(-1).lost == 0, "nothing lost, after a stop and another start neither"); hd.stop(); check(!d->held, "stopped: quiet given back"); check(d->faults.empty(), d->faults.empty() ? "every request as the firmware wants it" : d->faults[0].c_str()); }
  { rx::FakeSpec f; f.dead_at = 4; auto dv = std::make_unique<rx::FakeDev>(syn.data, syn.true_rate, ratio, f); rx::FakeDev *q = dv.get(); bool stuck = false; int asked = -1; { Hd hd(std::move(dv), [](Hd::Px &) {}, .01); q->begin(); try { hd.watch(5658, 1); for (int i = 0; i < 50; i++) hd.tick(1), std::this_thread::sleep_for(std::chrono::milliseconds(40)); } catch (const Hd::Stuck &) { stuck = true; } asked = q->asked_after_death; } check(stuck && asked == 0, "a chip that stops answering: said so, and asked nothing more"); }
  printf(bad ? "NOT all as expected\n" : "all as expected\n"); return bad != 0;
}
