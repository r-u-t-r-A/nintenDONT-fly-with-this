// HDZero in the app (src/hd.cpp) against a stand-in for the chip, in real time, and the gain's rule against a made-up amplifier.
#include <cstdio>
#include <cmath>
#include <cstring>
#include <array>
#include <string>
#include <unistd.h>
#include "hd.h"
#include "../hdzero/rx/fake.h"
#include "../hdzero/rx/osd.h"
#include "../hdzero/rx/synth.h"
// What must be on the picture where the OSD covers it all: the same drawn on black and on white. Right pixels, of how many
static std::pair<int, int> covered(rx::OsdPainter &p, const hdz::Osd &o, const uint32_t *px, int w, int h) {
  static std::vector<uint32_t> a, b; if (a.empty()) { a.assign(size_t(w) * size_t(h), 0xff000000); b.assign(a.size(), 0xffffffff); p.draw(o, reinterpret_cast<uint8_t *>(a.data()), w, h); p.draw(o, reinterpret_cast<uint8_t *>(b.data()), w, h); }
  int n = 0, ok = 0; for (size_t i = 0; i < a.size(); i++) if (a[i] == b[i]) n++, ok += px[i] == a[i]; return {ok, n};
}
int main(int argc, char **argv) {
  const std::string font = argc > 1 ? argv[1] : "swrx/ui/osd-font.bmp"; std::vector<std::string> screen(18); screen[0] = "50 WIDE" + std::string(38, '.') + "RIGHT"; screen[9] = std::string(24, ' ') + "rst"; screen[15] = "                    LOW BATTERY"; screen[17] = "  16.80";
  hdz::Osd sent; sent.cols = 50; sent.rows = 18; for (size_t r = 0; r < 18; r++) for (size_t c = 0; c < screen[r].size(); c++) sent.cell[r][c] = screen[r][c] == ' ' ? 0 : uint16_t(screen[r][c]);
  rx::OsdPainter paint;
  int bad = 0; const auto check = [&](bool ok, const char *what) { printf("%-5s %s\n", ok ? "ok" : "FAIL", what); bad += !ok; };
  // the rule: an amplifier of 3 dB a step, a converter that limits at 1000, signals over 50 dB. It must settle in the good range, soon, and stay.
  for (double db = -12; db <= 42; db += 4) {
    Hd::Agc g; int cut = 9, last = 0; const auto level = [&](int c, int i) { return std::min(1000., 90 * std::pow(10, (db - 3 * c) / 20) * (1 + .1 * std::sin(i * 1.7))); };
    for (int i = 0; i < 200; i++) if (const int s = g.step(level(cut, i), cut, 18)) cut += s, last = i;
    const double l = level(cut, 0); char t[99]; snprintf(t, sizeof t, "gain: %+3.0f dB -> %d steps off, level %4.0f, settled after %d readings", db, cut, l, last); check(last < 30 && ((l > 50 && l < 145) || cut == 0 || cut == 18), t);
  }
  // the antenna's rule: how often it changes in 20 s, looked at every 0.2 s, and where it ends
  const auto ants = [&](const char *what, int most, int end, auto state) { Hd::Ants g; int a = 1, n = 0; for (int i = 0; i < 100; i++) { const auto [lock, evm, pics] = state(a, i * .2); const int b = g.step(100 + i * .2, a, lock, evm, pics); n += b != a; a = b; } char t[120]; snprintf(t, sizeof t, "antenna: %s: %d changes, ends on %d", what, n, a); check(n <= most && (end < 0 || a == end), t); };
  struct A { bool lock; double evm; bool pics; };
  ants("both good", 0, 1, [](int, double) { return A{true, -19, true}; }); ants("the other one is better", 1, 0, [](int a, double) { return a ? A{true, -12, false} : A{true, -19, true}; });
  ants("a good signal without pictures", 7, -1, [](int, double) { return A{true, -18, false}; }); ants("no signal on this one", 1, 0, [](int a, double) { return a ? A{false, 0, false} : A{true, -19, true}; });
  { Hd::Ants g; int a = 1; double when = 0; g.step(0, 1, true, -19, true); for (double t = .2; t < 10 && a == 1; t += .2) { if (t < .3) g.gain(t); a = g.step(t, a, false, 0, false); when = t; } check(when > 1.5 && when < 2.2, "antenna: a new gain gets 1.5 s first"); }
  { // what is saved of the ring is what went in, with its gaps
    rx::Ring q(4096); for (uint64_t at = 0; at < 10000; at += 100) { q.gap({at * rx::FRAME_SAMPLES + 7, 50.5, 3, 1}); rx::Gap g; q.take_gap(~0ull, g); for (uint64_t f = at; f < at + 100; f++) std::memset(&q.mem[size_t(f % 4096) * rx::FRAME_BYTES], int(f % 251), rx::FRAME_BYTES); q.written = at + 100; }
    const std::string p = "/dev/shm/swrx-bench-" + std::to_string(getpid()); const uint64_t n = q.save(p, 24.8e6, 2000); size_t size = 0; bool ok = n == 2000; { const auto d = rx::map_file(p + ".ring", size); ok = ok && size == n * rx::FRAME_BYTES; for (size_t f = 0; ok && f < n; f++) ok = d.get()[f * rx::FRAME_BYTES + 5] == (8000 + f) % 251; } const auto g = rx::read_ring(p + ".txt");
    check(ok && g.rate == 24.8e6 && g.gaps.size() == 20 && g.gaps[1].at == 3007 && g.gaps[1].bad == 3, "the ring's newest frames and gaps saved, and read back"); remove((p + ".ring").c_str()); remove((p + ".txt").c_str()); }
  { // the OSD's painter: where a character lies, its two font pages, other sizes of picture, and nothing outside the picture
    check(!paint.load("/nonexistent") && !paint.ready() && paint.load(font) && paint.ready(), "OSD: the font loads, a missing one is said so");
    hdz::Osd o; o.cols = 50; o.rows = 18; o.cell[2][3] = 'A'; std::vector<uint32_t> v(960 * 720, 0xff808080); paint.draw(o, reinterpret_cast<uint8_t *>(v.data()), 960, 720); int in = 0, out = 0; for (int y = 0; y < 720; y++) for (int x = 0; x < 960; x++) if (v[size_t(y * 960 + x)] != 0xff808080) (x >= 69 && x < 87 && y >= 112 && y < 148 ? in : out)++;
    check(in > 60 && !out, "OSD: row 2, column 3 is at 69, 112 and 18 x 36"); bool solid = true; for (uint32_t q : v) solid &= q >> 24 == 255; check(solid, "OSD: the picture stays solid");
    auto v2 = std::vector<uint32_t>(960 * 720, 0xff808080); o.cell[2][3] = 'A' + 256; paint.draw(o, reinterpret_cast<uint8_t *>(v2.data()), 960, 720); check(v != v2, "OSD: the font's second page is another one");
    bool ok = true; for (auto [w, h, c, r] : {std::array{720, 536, 50, 18}, {1280, 720, 53, 20}, {1440, 1080, 53, 20}, {960, 720, 53, 20}, {64, 48, 50, 18}}) { o.cols = c; o.rows = r; for (auto &l : o.cell) for (auto &q : l) q = 511; std::vector<uint32_t> g(size_t(w) * size_t(h) + 2048, 0x12345678); paint.draw(o, reinterpret_cast<uint8_t *>(g.data() + 1024), w, h); for (size_t i = 0; i < 1024; i++) ok &= g[i] == 0x12345678 && g[g.size() - 1 - i] == 0x12345678; } check(ok, "OSD: full screens on five sizes of picture, nothing written outside"); }
  rx::SynthSpec s; s.osd = screen; s.frames = 84; s.snr_db = 24; s.level = 85; s.damage = false; s.ppm = 520; const double ratio = 1.47265625; s.rate = 40e6 * std::floor(ratio * 16384) / 16384 * 32 / 76;
  rx::Synth syn = rx::make_synth(s); syn.cells = {}; syn.carrier = {}; auto dev = std::make_unique<rx::FakeDev>(syn.data, syn.true_rate, ratio, rx::FakeSpec{}); rx::FakeDev *d = dev.get();
  std::atomic<bool> size{true}; std::atomic<int> n{0}, with{0}, without{0}; std::atomic<bool> drawn{true}; { Hd hd(std::move(dev), [&](Hd::Px &q, int w, int h) { n++; if (w != 960 || h != 720) { size = false; return; } if (n % 4) return; const auto [ok, all] = covered(paint, sent, q->data(), w, h); if (all > 1000 && ok == all) with++; else if (!drawn && ok < all / 4) without++; }, .01); check(!hd.osd_font("/nonexistent") && hd.osd_font(font), "the app takes the font"); d->begin();
    hd.watch(5658, -1); const int from = n; bool lock = false; double evm = 0, left0 = d->left(); while (d->left() > .25) { static bool again = true; if (d->left() < .5 && hd.osd) hd.osd = drawn = false; if (again && d->left() < .9) { again = false; hd.stop(); hd.watch(5658, -1); } const auto t = hd.tick(-1); lock |= t.lock; if (t.evm) evm = t.evm; std::this_thread::sleep_for(std::chrono::milliseconds(40)); }
    const double f = (n - from) / (left0 - d->left() - .12); printf("      %d pictures, %.1f a second, evm %.1f dB, %.2f s from the command to the threads\n", n - from, f, evm, double(s.frames) / 60 - left0);
    check(lock && f > 45, "pictures come, locked"); std::vector<std::complex<float>> x; double r = 0; check(hd.samples(x, r) && x.size() > 8000 && std::abs(r - 24.81) < .1, "samples for the spectrum");
    printf("      OSD right in %d pictures looked at, gone in %d after it was switched off\n", with.load(), without.load()); check(with >= 3 && without >= 2, "the flight controller's OSD is in the pictures, every character, and goes when switched off"); check(d->width == (1 | 1 << 3), "the wider filter is asked for: 110");
    check(size, "their size"); check(hd.tick(-1).lost == 0, "nothing lost, after a stop and another start neither"); hd.stop(); check(!d->held, "stopped: quiet given back"); check(d->faults.empty(), d->faults.empty() ? "every request as the firmware wants it" : d->faults[0].c_str()); }
  { rx::FakeSpec f; f.dead_at = 4; auto dv = std::make_unique<rx::FakeDev>(syn.data, syn.true_rate, ratio, f); rx::FakeDev *q = dv.get(); bool stuck = false; int asked = -1; { Hd hd(std::move(dv), [](Hd::Px &, int, int) {}, .01); q->begin(); try { hd.watch(5658, 1); for (int i = 0; i < 50; i++) hd.tick(1), std::this_thread::sleep_for(std::chrono::milliseconds(40)); } catch (const Hd::Stuck &) { stuck = true; } asked = q->asked_after_death; } check(stuck && asked == 0, "a chip that stops answering: said so, and asked nothing more"); }
  { rx::FakeSpec f; f.filter = false; auto dv = std::make_unique<rx::FakeDev>(syn.data, syn.true_rate, ratio, f); rx::FakeDev *q = dv.get(); int k = 0; { Hd hd(std::move(dv), [&](Hd::Px &, int, int) { k++; }, .01); q->begin(); hd.watch(5658, 1); for (int i = 0; i < 15; i++) hd.tick(1), std::this_thread::sleep_for(std::chrono::milliseconds(40)); hd.stop(); } check(k > 15 && q->width == -1 && q->faults.empty(), q->faults.empty() ? "firmware without the wider filter: pictures all the same, and it is never asked for it" : q->faults[0].c_str()); }
  printf(bad ? "NOT all as expected\n" : "all as expected\n"); return bad != 0;
}
