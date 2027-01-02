#include "hd.h"
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include "../hdzero/rx/chip.h"
#include "../hdzero/rx/rate.h"
#include "../hdzero/rx/receiver.h"
constexpr int kCut = 9;      // where the gain begins, half way down
static double secs() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static void normal(int nice) { sched_param p{}; pthread_setschedparam(pthread_self(), SCHED_OTHER, &p); setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), nice); }      // the radio thread's real-time priority is inherited, and not wanted here
// rx::Stuck becomes ours, so that main need not know rx
template <class F> static auto guard(std::atomic<bool> &dead, F f) { try { return f(); } catch (const rx::Stuck &e) { dead = true; throw Hd::Stuck(e.what()); } }

// Level: rms of Q, of 2047. 60-130 is good at 24.8 MS/s: below, the converter's steps and the amplifiers' noise show; above 147 the damaged first
// words can no longer be told for certain. A step is 2 to 5 dB, so the two limits lie more than two steps apart and it never hunts.
int Hd::Agc::step(double level, int cut, int most) {
  if (!(level > 0)) return 0;
  slow = slow ? slow + .5 * (level - slow) : level;
  if (slow > 130 && cut < most) { const int n = std::min(most - cut, slow > 400 ? 4 : slow > 220 ? 2 : 1); reset(); return n; }      // too strong: at once
  if (slow < 58 && cut > 0) { if (++calm >= 3) { const int n = std::min(cut, slow < 22 ? 3 : slow < 36 ? 2 : 1); reset(); return -n; } } else calm = 0;      // too weak: when it lasts, a fade is over sooner
  return 0;
}

Hd::Hd(const std::string &ifname, OnPicture f) : Hd([&] { std::atomic<bool> d{false}; return guard(d, [&] { return rx::open_dev(ifname); }); }(), std::move(f), 2.2) {}
Hd::Hd(std::unique_ptr<rx::Dev> d, OnPicture f, double settle) : _dev(std::move(d)), _f(std::move(f)) { rx::ChipOptions o; o.settle = settle; _chip = std::make_unique<rx::Chip>(*_dev, o); guard(_dead, [&] { _chip->open(); }); _chip->use(1, kCut); }
Hd::~Hd() { close(); if (!_dead) try { _chip->home(); } catch (const std::exception &e) { fprintf(stderr, "hdzero: %s\n", e.what()); } }
void Hd::close() { _stop = true; if (_w.joinable()) _w.join(); if (_r.joinable()) _r.join(); _ring.reset(); _stop = false; }
void Hd::stop() { close(); { std::lock_guard<std::mutex> l(_m); if (_err) { auto e = std::move(_err); _err = nullptr; std::rethrow_exception(e); } } if (!_dead) guard(_dead, [&] { _chip->finish(); }); }

Hd::Heard Hd::hear(double ms) {
  Heard h; h.ant = _chip->antenna(); std::vector<float> re, im; std::vector<std::pair<size_t, size_t>> p;
  for (int i = 0; i < 4; i++) if (guard(_dead, [&] { return _chip->listen(ms, re, im, p); })) break;
  if (re.empty()) return h;
  double a = 0; for (float v : im) a += double(v) * v; h.level = std::sqrt(a / double(im.size())) * 2048;
  rx::estimate_rate(re.data(), im.data(), p, _chip->rate(), &h.quality); const double q = std::clamp(h.quality, 1e-4, .9999); h.snr = 10 * std::log10(q / (1 - q));
  return h;
}
Hd::Heard Hd::listen(int mhz) {
  guard(_dead, [&] { _chip->tune(mhz); _chip->calibrate(); }); Heard best;
  for (int a : {1, 0}) { int cut = kCut; Heard h; for (int i = 0; i < 6; i++) { _chip->use(a, cut); h = hear(6); Agc g; int s = 0; for (int k = 0; k < 3 && !s; k++) s = g.step(h.level, cut, rx::Chip::MAX_CUT); if (!s) break; cut += s; } if (h.quality > best.quality || best.level == 0) best = h; }
  return best;
}
void Hd::watch(int mhz, int ant) {
  close(); { std::lock_guard<std::mutex> l(_m); _err = nullptr; _now = Now{}; }
  Heard h = listen(mhz); _score[0] = _score[1] = -99; if (ant >= 0) h.ant = ant;      // (listen() leaves the last antenna's gain: the other's is a step or two off, the loop sees to it)
  _chip->use(h.ant, std::max(0, _chip->cut())); _agc.reset(); _bad = 0; _moved = _changed = _t0 = secs(); _p0 = 0; _n = _seen = 0; _new = false;
  _ring = std::make_unique<rx::Ring>(1 << 17); { std::lock_guard<std::mutex> l(_m); _now.mhz = _chip->rate() / 1e6; _now.ant = h.ant; _now.cut = _chip->cut(); }
  const auto died = [this](std::exception_ptr e) { std::lock_guard<std::mutex> l(_m); if (!_err) _err = e; _stop = true; };
  _w = std::thread([this, died] { normal(-15); try { guard(_dead, [&] { _chip->run(*_ring, _stop); }); } catch (...) { died(std::current_exception()); } });
  _r = std::thread([this, died] { normal(-10); try {
    rx::Options o; o.rate = _chip->rate(); o.wait = false; o.report_s = .2; o.lift = 6; rx::RingSource src(*_ring); src.hurry(uint32_t(.06 * o.rate / rx::FRAME_SAMPLES), uint32_t(.01 * o.rate / rx::FRAME_SAMPLES)); uint64_t n = 0; o.buffer = [this] { if (!_px) _px = buffer ? buffer() : nullptr; if (!_px) _px = std::make_shared<std::vector<uint32_t>>(); _px->resize(size_t(W) * H); return reinterpret_cast<uint8_t *>(_px->data()); };
    rx::receive(src, o, [&](const uint8_t *, int, int r1, const uint8_t *, size_t) { if (r1 * 8 == H) { _f(_px); n++; std::lock_guard<std::mutex> l(_m); _now.pictures = n; } }, nullptr, [&](const rx::Stats &s) {
      std::lock_guard<std::mutex> l(_m); _now.evm = s.st.evm_db; _now.snr = -s.st.evm_db; _now.lock = s.st.locked; _now.level = s.level; _now.lost = s.skipped_frames; _new = true; });
  } catch (...) { died(std::current_exception()); } });
}
Hd::Now Hd::tick(int ant) {
  Now n; bool fresh; { std::lock_guard<std::mutex> l(_m); if (_err) { auto e = std::move(_err); _err = nullptr; std::rethrow_exception(e); } n = _now; fresh = _new; _new = false; }
  const double t = secs(); int a = _chip->antenna(), c = _chip->cut();
  if (fresh && t - _changed > .35) {      // what was asked for last has to arrive first: a recording's end, and what waits in the ring
    const int s = _agc.step(n.level, c, rx::Chip::MAX_CUT);
    if (s) { c += s; static const bool lg = getenv("SWRX_GAIN"); if (lg) fprintf(stderr, "HD gain: level %.0f, antenna %d, %d steps off now\n", n.level, a, c); }
    // The antenna: pictures are right down to some -15 dB. Worse for half a second: the other one, and back if that is no better.
    const bool good = n.lock && n.evm < -13.5 && n.pictures > _seen; _seen = n.pictures; _score[a] = n.lock ? -n.evm : 0; if (good) _bad = t;
    if (ant >= 0) { if (ant != a) a = ant; }
    else if (!s && t - std::max(_bad, _moved) > (_score[a ^ 1] > _score[a] + 1 || _score[a ^ 1] < 0 ? .6 : 3)) { a ^= 1; _moved = _bad = t; static const bool lg = getenv("SWRX_GAIN"); if (lg) fprintf(stderr, "HD antenna %d: %.1f dB here, %.1f dB there last\n", a, _score[a ^ 1], _score[a]); }
    if (a != _chip->antenna() || c != _chip->cut()) { _chip->use(a, c); _changed = t; }
  }
  if (t - _t0 > 1) { const double f = double(n.pictures - _p0) / (t - _t0); _p0 = n.pictures; _t0 = t; std::lock_guard<std::mutex> l(_m); _now.fps = n.fps = f; }
  n.behind = double(_ring->written - _ring->taken) * rx::FRAME_SAMPLES / _chip->rate() * 1e3; n.ant = a; n.cut = c; n.lock = n.lock && t - std::max(_bad, _changed) < 1.5; return n;
}
bool Hd::samples(std::vector<std::complex<float>> &x, double &rate) const {
  constexpr uint64_t F = 300; if (!_ring || !_chip) return false; const uint64_t w = _ring->written; if (w < 2 * F) return false; rate = _chip->rate() / 1e6; x.clear();
  for (uint64_t f = w - F; f < w; f++) { const auto *q = reinterpret_cast<const int16_t *>(&_ring->mem[size_t(f % _ring->frames) * rx::FRAME_BYTES]); for (int i = 1; i < rx::FRAME_SAMPLES; i++) x.emplace_back(float(q[2 * i]) * 16, float(q[2 * i + 1]) * 16); }
  std::complex<float> m = 0; for (auto &v : x) m += v; m /= float(x.size()); for (auto &v : x) v -= m; return true;      // (a frame's damaged first word is left out: a step of one sample, seen nowhere)
}
