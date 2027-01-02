#include "fake.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <thread>

namespace rx {

namespace {
constexpr uint32_t K = 0x35565046, REPLY = 0x2110A0 + 1628, LIVE = 0x2110A0 + 1876, STARTS = 0x2110A0 + 1152;
double wall() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void nap(double us) { std::this_thread::sleep_for(std::chrono::duration<double, std::micro>(us)); }
}  // namespace

FakeDev::FakeDev(const std::vector<uint8_t> &air, double rate, double ratio, FakeSpec s) : air_(air), n_air_(air.size() / 128 * 30), rate_(rate), ratio_(ratio), s_(s), mem_(size_t(RING_FRAMES) * 32), g_(s.seed) {
  for (auto [a, b] : s.runs) for (int q = a; q <= b; q++) buf_.push_back(q);
  mem = reinterpret_cast<uint8_t *>(mem_.data()), cached = s.cached ? mem : nullptr, ram = ram_, bus = 0xFF400000;
  set(LIVE + 8, 1);   // left over from before
  begin();
}
void FakeDev::begin() { t0_ = wall(); }
double FakeDev::us() const { return (wall() - t0_) * 1e6; }
double FakeDev::left() const { return double(n_air_) / rate_ - (wall() - t0_); }

std::vector<uint8_t> FakeDev::io(uint32_t cmd, const void *in, size_t nin, size_t nout) {
  std::vector<uint8_t> out(nout);
  const auto *d = static_cast<const uint8_t *>(in);
  const auto r32 = [&](size_t at) { uint32_t v = 0; if (at + 4 <= nin) std::memcpy(&v, d + at, 4); return v; };
  const auto r16 = [&](size_t at) { uint16_t v = 0; if (at + 2 <= nin) std::memcpy(&v, d + at, 2); return v; };
  if (dead_) { asked_after_death++; throw Refused("dead", EIO); }
  if (cmd == 0x710) { std::memcpy(out.data(), "FPV3", 4); return out; }
  if (cmd == 0x718) { held = false; return out; }
  if (cmd == 0x715) { if (!s_.filter) throw Refused("too short", 14); const uint32_t h[2] = {K, r32(0) == K ? 0u : 2u}; if (r32(0) == K) faults.push_back("the filter read"); std::memcpy(out.data(), h, 8); return out; }
  if (cmd != 0x719) return out;
  const uint32_t op = r32(4);
  uint32_t x[27] = {K};
  uint32_t ev[32] = {};
  const auto reply = [&] { std::memcpy(out.data(), x, sizeof x), std::memcpy(out.data() + sizeof x, ev, sizeof ev); return out; };
  if (r32(0) != K) { faults.push_back("key"); x[1] = 2; return reply(); }
  if (op == 12 || op == 13) { held = op == 13; return reply(); }
  if (!held) faults.push_back("not quiet");
  for (uint32_t a = REPLY; a < REPLY + 236; a += 4) set(a, 0);
  for (uint32_t k = 0; k < 3; k++) set(LIVE + 4 * k, 0);
  const auto tsf = [&](double u) { return uint32_t(int64_t(5e6 + u)) ; };
  nap(op == 17 ? s_.pause_ms * 1e3 : 300);
  x[2] = 4, x[3] = 1, x[25] = 1 << 16, x[26] = tsf(us()), x[7] = phys(v_);
  set(REPLY + 104, x[26]);
  if (op == 11) {
    if (r32(20) & 0x200) { uint16_t o[64] = {}; for (size_t k = 0; k < 59; k++) o[k] = uint16_t(buf_[(v_ / 128 + k) % buf_.size()]); std::memcpy(ev, o, sizeof o); }
    std::fill_n(mem_.begin(), 128 * 32, 0x1234u);
    v_ += 60 * 125 + 42;
    return reply();
  }
  if (op != 17) { faults.push_back("op " + std::to_string(op)); x[1] = 2; return reply(); }
  const uint32_t total = r32(8), limit = r16(76), nr = r32(88);
  // the place and the runs, as they must be
  const uint32_t want = phys(v_);
  size_t k0 = 0;
  while (!(0x5000u + 128 * uint32_t(s_.runs[k0].first) <= want && want < 0x5000u + 128 * uint32_t(s_.runs[k0].second + 1))) k0++;
  bool right = r32(16) == want && nr == s_.runs.size();
  for (size_t i = 0; i < s_.runs.size(); i++) { const auto &q = s_.runs[(k0 + i) % s_.runs.size()]; right = right && r32(92 + 8 * i) == 0x5000u + 128 * uint32_t(q.first) && r32(96 + 8 * i) == 128 * uint32_t(q.second - q.first + 1); }
  if (!right) faults.push_back("wrong place or runs");
  const uint32_t core = r16(46), wide = core >> 4;
  if (wide && (!s_.filter || wide >> 9 != 1)) { faults.push_back("a filter the firmware does not take"); x[1] = 2; return reply(); }
  if ((core & 15) > 1) faults.push_back("antenna");
  width = wide ? int(wide & 511) : -1;
  if (limit < 1 || limit > 1800 || total & 127 || total > 1 << 22 || r16(44) < 320 || r16(44) > 500 || r32(12) != bus) faults.push_back("request out of bounds");
  const int me = ++n17_;
  if (s_.dead_at && me == s_.dead_at) { dead_ = true; throw Refused("driver", EIO); }
  x[20] = 166 | uint32_t(ratio_ * 16384) << 16;
  if (s_.moved_every && me % s_.moved_every == 0) { v_ += 1000, x[7] = phys(v_), v_ += 60 * 125 + 42; return reply(); }
  set(REPLY + 8, 4);
  const bool no_rate = s_.no_rate_every && me % s_.no_rate_every == 0;
  // one piece of recording after another
  const int64_t end = 30 * (int64_t(total) - 3) - 8;
  int64_t first = 0, upto = 128 * int64_t(s_.runs[k0].second + 1) - (int64_t(want) - 0x5000), stop = 0;   // of this run: its first sample, where the next begins
  size_t seg = k0;
  uint32_t ns = 0;
  double at = us() + 400, next_stall = s_.stall_every_ms > 0 ? at + s_.stall_every_ms * 1e3 : 1e30;
  const double began = us();
  std::uniform_real_distribution<double> lose(1.75, 2.45), run_ahead(0, s_.late_us);
  int64_t air = 0, made = 0, f = 0, was = -1;            // air: where sample `first` comes from; f: frames in the memory; was: the end of the piece before
  const auto begin_piece = [&] {
    air = int64_t(at * rate_ / 1e6);
    const uint32_t b = STARTS + 12 * (ns & 15);
    set(b, uint32_t(first)), set(b + 4, uint32_t(ns ? stop : 0xDEAD)), set(b + 8, tsf(at)), set(REPLY + 84, ++ns);
  };
  uint32_t frames = total;
  const auto stop_of = [&] { return upto - (s_.runs[seg].second == 735 ? 16 : 1); };   // RUN_END
  // where the samples come from, piece by piece: needed a little after the recorder has passed
  struct Piece { int64_t first, air, good; };
  std::vector<Piece> pc;
  double due = at;
  bool started = false;
  while (f < int64_t(frames) - 1) {
    const double t = us();
    while (frames == total && t >= due) {                // the recorder up to t
      if (!started) { lost.push_back(pc.empty() ? -1 : double(int64_t(at * rate_ / 1e6) - pc.back().air - (first - pc.back().first))); begin_piece(), pc.push_back({first, air, 0}), started = true; if (ns == 1 && no_rate) { frames = 256; break; } }
      const double e = at + double(stop_of() - first) * 1e6 / rate_;
      if (next_stall < e && t >= next_stall) {            // it rests
        stop = first + int64_t((next_stall - at) * rate_ / 1e6), stop = (stop + 3) & ~int64_t(3);
        pc.back().good = stop, first = stop, at = due = next_stall + 150, next_stall += s_.stall_every_ms * 1e3, started = false, made = stop;
        continue;
      }
      if (t < e || stop_of() >= end) { made = std::min(end, first + int64_t((t - at) * rate_ / 1e6)); break; }
      stop = stop_of(), pc.back().good = stop, first = upto, seg = (seg + 1) % s_.runs.size(), upto += 128 * (s_.runs[seg].second - s_.runs[seg].first + 1);
      at = due = e + lose(g_), started = false, made = first;
    }
    const bool halt = ram_[(LIVE + 8 - PAGE) >> 2], over = t - began > limit * 1e3;
    if (frames == total && started && (halt || over)) {
      frames = uint32_t(((made / 30 + 120 + 128) & ~int64_t(127)));
      frames = std::min(frames, total), ev[30] = halt ? 1 : 2, ev[31] = frames;
      pc.back().good = made;
    }
    if (no_rate && frames == 256 && !ev[31]) ev[31] = 256, made = 1600;
    set(LIVE, uint32_t(started || !pc.empty() ? made : 0));
    const int64_t g = frames != total || made >= end ? int64_t(frames) - 1 : std::max<int64_t>(f, made / 30 + 1);
    set(LIVE + 4, uint32_t(g));
    if (g > f) nap(run_ahead(g_) * .5);                   // counted, not arrived
    for (; f < g; f++) {
      uint32_t *w = &mem_[size_t(f % RING_FRAMES) * 32];
      if (f < 2) { std::fill_n(w, 32, 0x77770000u); continue; }
      for (int64_t n = 30 * (f - 2), i = 0; i < 30; i++, n++) {
        size_t p = pc.size() - 1;
        while (p && pc[p].first > n) p--;
        const int64_t good = p + 1 < pc.size() || pc[p].good ? pc[p].good : end;
        // not recorded, and the first sample after a start: what the packet memory held one round before
        const bool old = n >= good || (n == pc[p].first && p);
        uint32_t v = sample(pc[p].air + (n - pc[p].first) - (old ? int64_t(128 * buf_.size()) : 0));
        if (!i) v &= 0xF0FFFFFF;
        reinterpret_cast<volatile uint32_t *>(w)[i] = v;
      }
      w[30] = w[31] = 0;
    }
    nap(100);
  }
  (void)was;
  set(REPLY + 84, ns);
  x[6] = uint32_t(made), x[8] = x[9] = frames, x[11] = 2900, x[21] = ns, x[19] = uint32_t(us() - began);
  if (s_.stall_every_ms > 0) x[10] = uint32_t((us() - began) / 1e3 / s_.stall_every_ms);
  v_ += uint64_t(30) * (frames - 3) + 42;
  nap(2000);
  return reply();
}

}  // namespace rx
