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
#include "../hdzero/rx/osd.h"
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

// A good signal that gives no pictures is no matter of the antenna: the other one is tried after three seconds of it, not after half of one. (It went to and
// fro every 0.6 s on R3, and each time the decoder began anew.) And a new gain gets its time first.
int Hd::Ants::step(double t, int a, bool lock, double evm, bool pictures) {
  const bool fine = lock && evm < -13.5; score[a] = lock ? -evm : 0; if (fine && pictures) bad = t;
  if (t - gained < 1.5 || t - std::max(bad, moved) <= (!fine && (score[a ^ 1] > score[a] + 1 || score[a ^ 1] < 0) ? .6 : 3)) return a;
  moved = bad = t; return a ^ 1;
}
std::string Hd::why(const Now &n, const Now &b) {
  char t[120]; if (n.held > b.held) return "a video mode the decoder does not know"; if (!n.lock && n.locks == b.locks) return "no signal found";
  snprintf(t, sizeof t, "found %llu times, %llu pictures given up%s", (unsigned long long)(n.locks - b.locks), (unsigned long long)(n.dropped - b.dropped), n.dropped == b.dropped ? ": no picture began" : ""); return t;
}
// SWRX_HDDUMP=1: locked, a good signal and no picture for 1.5 s: the last second as it came, for hdzrx decode. Three times at most, 100 MB each
void Hd::dump(double t) {
  static const bool on = getenv("SWRX_HDDUMP"); if (!on || _saved == 3 || t - _pic < 1.5) return;
  _pic = t; if (_save.joinable()) _save.join(); _saved++;
  _save = std::thread([this, n = _saved, rate = _chip->rate()] { normal(5); const std::string p = "/dev/shm/hdz-" + std::to_string(n); const auto f = _ring->save(p, rate, uint64_t(rate / rx::FRAME_SAMPLES)); fprintf(stderr, "HDZero: %.0f ms saved as %s.ring\n", double(f) * rx::FRAME_SAMPLES / rate * 1e3, p.c_str()); });
}

Hd::Hd(const std::string &ifname, OnPicture f) : Hd([&] { std::atomic<bool> d{false}; return guard(d, [&] { return rx::open_dev(ifname); }); }(), std::move(f), 2.2) {}
Hd::Hd(std::unique_ptr<rx::Dev> d, OnPicture f, double settle) : _dev(std::move(d)), _f(std::move(f)) { rx::ChipOptions o; o.settle = settle; _chip = std::make_unique<rx::Chip>(*_dev, o); guard(_dead, [&] { _chip->open(); }); _chip->use(1, kCut); }
Hd::~Hd() { close(); if (!_dead) try { _chip->home(); } catch (const std::exception &e) { fprintf(stderr, "hdzero: %s\n", e.what()); } }
bool Hd::osd_font(const std::string &bmp) { auto p = std::make_unique<rx::OsdPainter>(); if (!p->load(bmp)) return false; _osd = std::move(p); return true; }
void Hd::close() { _stop = true; if (_w.joinable()) _w.join(); if (_r.joinable()) _r.join(); if (_save.joinable()) _save.join(); _ring.reset(); _stop = false; }
void Hd::stop() { close(); { std::lock_guard<std::mutex> l(_m); if (_err) { auto e = std::move(_err); _err = nullptr; std::rethrow_exception(e); } } if (!_dead) guard(_dead, [&] { _chip->finish(); }); }

Hd::Heard Hd::hear(double ms) {
  Heard h; h.ant = _chip->antenna(); std::vector<int16_t> re, im; std::vector<std::pair<size_t, size_t>> p;
  for (int i = 0; i < 4; i++) if (guard(_dead, [&] { return _chip->listen(ms, re, im, p); })) break;
  if (re.empty()) return h;
  double a = 0; for (const int v : im) a += double(v * v); h.level = std::sqrt(a / double(im.size())) * 2048 / rx::UNIT;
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
  Heard h = listen(mhz); if (ant >= 0) h.ant = ant;      // (listen() leaves the last antenna's gain: the other's is a step or two off, the loop sees to it)
  _chip->use(h.ant, std::max(0, _chip->cut())); _agc.reset(); _ants = {}; _ants.moved = _changed = _pic = _t0 = secs(); _p0 = 0; _n = _seen = 0; _new = false; _locked = 0;
  _ring = std::make_unique<rx::Ring>(getenv("SWRX_HDDUMP") ? 1 << 20 : 1 << 17); { std::lock_guard<std::mutex> l(_m); _now.mhz = _chip->rate() / 1e6; _now.ant = h.ant; _now.cut = _chip->cut(); }
  const auto died = [this](std::exception_ptr e) { std::lock_guard<std::mutex> l(_m); if (!_err) _err = e; _stop = true; };
  _w = std::thread([this, died] { normal(-15); try { guard(_dead, [&] { _chip->run(*_ring, _stop); }); } catch (...) { died(std::current_exception()); } });
  _r = std::thread([this, died] { normal(-10); try {
    rx::Options o; o.rate = _chip->rate(); o.wait = false; o.report_s = .2; o.lift = 6; rx::RingSource src(*_ring); src.hurry(uint32_t(.06 * o.rate / rx::FRAME_SAMPLES), uint32_t(.01 * o.rate / rx::FRAME_SAMPLES)); uint64_t n = 0; o.buffer = [this](const hdz::Mode &m) { if (!_px) _px = buffer ? buffer() : nullptr; if (!_px) _px = std::make_shared<std::vector<uint32_t>>(); _px->resize(size_t(m.w) * size_t(m.h)); return reinterpret_cast<uint8_t *>(_px->data()); };
    if (_osd) o.osd = [this](uint8_t *p, const hdz::Mode &m, const hdz::Osd &q) { if (osd) _osd->draw(q, p, m.w, m.h); };
    rx::receive(src, o, [&](const uint8_t *, const hdz::Mode &m, int, int r1, const uint8_t *, size_t) { if (r1 == m.rows) { _f(_px, m.w, m.h); n++; std::lock_guard<std::mutex> l(_m); _now.pictures = n; } }, nullptr, [&](const rx::Stats &s) {
      std::lock_guard<std::mutex> l(_m); _now.evm = s.st.evm_db; if (s.st.locked) _now.snr = std::isnan(_now.snr) ? -s.st.evm_db : _now.snr + .2 * (-s.st.evm_db - _now.snr);      // (to be shown: over a second. The rules go by evm)
       _now.lock = s.st.locked; _now.level = s.level; _now.lost = s.skipped_frames; _now.full = s.st.mode->fps(); _now.mode = s.st.mode->name; _now.locks = s.locks; _now.dropped = s.st.dropped; _now.held = s.st.held;
      static thread_local uint64_t j = 0, b = 0; if (s.judged < j) j = b = 0; if (s.judged - j > 200000) { _now.bad = 100 * double(s.bad - b) / double(s.judged - j); j = s.judged; b = s.bad; } _new = true; });
  } catch (...) { died(std::current_exception()); } });
}
Hd::Now Hd::tick(int ant) {
  Now n; bool fresh; { std::lock_guard<std::mutex> l(_m); if (_err) { auto e = std::move(_err); _err = nullptr; std::rethrow_exception(e); } n = _now; fresh = _new; _new = false; }
  const double t = secs(); int a = _chip->antenna(), c = _chip->cut();
  if (fresh && t - _changed > .35) {      // what was asked for last has to arrive first: a recording's end, and what waits in the ring
    const int s = _agc.step(n.level, c, rx::Chip::MAX_CUT);
    if (s) { c += s; static const bool lg = getenv("SWRX_GAIN"); if (lg) fprintf(stderr, "HD gain: level %.0f, antenna %d, %d steps off now\n", n.level, a, c); }
    if (s) _ants.gain(t);
    const bool came = n.pictures > _seen; _seen = n.pictures; if (came || !n.lock || n.evm > -13.5) _pic = t; dump(t);
    const int b = _ants.step(t, a, n.lock, n.evm, came);
    if (ant >= 0) a = ant;
    else if (!s && b != a) { a = b; static const bool lg = getenv("SWRX_GAIN"); if (lg) fprintf(stderr, "HD antenna %d: %.1f dB here, %.1f dB there last\n", a, _ants.score[a ^ 1], _ants.score[a]); }
    if (a != _chip->antenna() || c != _chip->cut()) { _chip->use(a, c); _changed = t; }
  }
  if (t - _t0 > 1) { const double f = double(n.pictures - _p0) / (t - _t0); _p0 = n.pictures; _t0 = t; std::lock_guard<std::mutex> l(_m); _now.fps = n.fps = f; }
  n.copy = _chip->stats().copy_s; n.stale = _chip->stats().stale;
  n.behind = double(_ring->written - _ring->taken) * rx::FRAME_SAMPLES / _chip->rate() * 1e3; n.ant = a; n.cut = c; if (n.lock) _locked = t;      // (a moment without is not shown: the page would begin its signal bars anew)
  n.lock = t - _locked < 1 && t - std::max(_ants.bad, _changed) < 1.5; return n;
}
bool Hd::samples(std::vector<std::complex<float>> &x, double &rate) const {
  constexpr uint64_t F = 300; if (!_ring || !_chip) return false; const uint64_t w = _ring->written; if (w < 2 * F) return false; rate = _chip->rate() / 1e6; x.clear();
  for (uint64_t f = w - F; f < w; f++) { const auto *q = reinterpret_cast<const int16_t *>(&_ring->mem[size_t(f % _ring->frames) * rx::FRAME_BYTES]); for (int i = 1; i < rx::FRAME_SAMPLES; i++) x.emplace_back(float(q[2 * i]) * 16, float(q[2 * i + 1]) * 16); }
  std::complex<float> m = 0; for (auto &v : x) m += v; m /= float(x.size()); for (auto &v : x) v -= m; return true;      // (a frame's damaged first word is left out: a step of one sample, seen nowhere)
}
