#include "chip.h"
#include <sched.h>
#include <pthread.h>

#include <linux/netlink.h>
#include <net/if.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <system_error>
#include <chrono>

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
using cf = std::complex<float>;
namespace {
constexpr uint32_t kKey = 0x35565046;
bool s_stuck = false;
void put(std::vector<uint8_t> &b, const void *p, size_t n) { auto *c = static_cast<const uint8_t *>(p); b.insert(b.end(), c, c + n); }
void attr(std::vector<uint8_t> &b, uint16_t type, const void *p, size_t n) {
  const uint16_t h[2] = {uint16_t(4 + n), type};
  put(b, h, 4); put(b, p, n); b.resize((b.size() + 3) & ~size_t(3));
}
template <class F> void attrs(const uint8_t *p, size_t n, F f) {
  while (n >= 4) {
    uint16_t l, t; memcpy(&l, p, 2); memcpy(&t, p + 2, 2);
    if (l < 4 || l > n) break;
    f(t & 0x3fff, p + 4, size_t(l - 4));
    const size_t a = (l + 3u) & ~3u;
    if (a >= n) break;
    p += a; n -= a;
  }
}
[[noreturn]] void fail(const std::string &s) { throw std::runtime_error(s); }
}  // namespace

Chip::Chip(const std::string &ifname) {
  _idx = if_nametoindex(ifname.c_str());
  if (!_idx) fail("no wifi interface " + ifname);
  _fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
  sockaddr_nl a{}; a.nl_family = AF_NETLINK;
  timeval tv{6, 0}; int buf = 1 << 18;
  if (_fd < 0 || bind(_fd, reinterpret_cast<sockaddr *>(&a), sizeof a)) fail("netlink socket");
  setsockopt(_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); setsockopt(_fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf);
  std::vector<uint8_t> b; attr(b, 2, "nl80211", 8);
  const auto r = req(3, b, 1);
  attrs(r.data(), r.size(), [&](int t, const uint8_t *p, size_t) { if (t == 1) memcpy(&_fam, p, 2); });
}
Chip::~Chip() { { std::lock_guard<std::mutex> l(_fm); _fstop = true; _fcv.notify_all(); } if (_fth.joinable()) _fth.join(); try { quiet(false); } catch (...) {} if (_map) munmap(const_cast<uint8_t *>(_map), 4 << 20); if (_mfd >= 0) close(_mfd); if (_fd >= 0) close(_fd); }

// For nl80211 vendor replies: the joined data. For others: the first message's attributes.
std::vector<uint8_t> Chip::req(uint8_t cmd, const std::vector<uint8_t> &body, uint8_t ver) {
  const uint32_t seq = ++_seq;
  nlmsghdr h{uint32_t(20 + body.size()), _fam, NLM_F_REQUEST | NLM_F_ACK, seq, 0};
  const uint8_t g[4] = {cmd, ver, 0, 0};
  std::vector<uint8_t> m; put(m, &h, 16); put(m, g, 4); put(m, body.data(), body.size());
  if (send(_fd, m.data(), m.size(), 0) != ssize_t(m.size())) fail(std::string("send: ") + strerror(errno));
  std::vector<uint8_t> out;
  static thread_local std::vector<uint8_t> rx(1 << 16);
  for (;;) {
    const ssize_t n = recv(_fd, rx.data(), rx.size(), 0);
    if (n < 0) { if (errno == EINTR) continue; fail("the wifi driver does not answer"); }
    for (size_t o = 0; o + 16 <= size_t(n);) {
      memcpy(&h, &rx[o], 16);
      if (h.nlmsg_len < 16 || o + h.nlmsg_len > size_t(n)) break;
      const uint8_t *p = &rx[o + 16]; const size_t l = h.nlmsg_len - 16;
      o += (h.nlmsg_len + 3) & ~3u;
      if (h.nlmsg_seq != seq) continue;
      if (h.nlmsg_type == NLMSG_ERROR) {
        int e; memcpy(&e, p, 4);
        if (e) throw std::system_error(-e, std::generic_category(), "chip command");
        return out;
      }
      if (l < 4) continue;
      if (ver) { put(out, p + 4, l - 4); continue; }
      attrs(p + 4, l - 4, [&](int t, const uint8_t *v, size_t vn) {
        if (t != 197) return;
        const uint8_t *d = nullptr; size_t dn = 0; uint16_t len = 0;
        attrs(v, vn, [&](int k, const uint8_t *q, size_t qn) { if (k == 2) d = q, dn = qn; else if (k == 1) memcpy(&len, q, 2); });
        if (d) put(out, d, len && len < dn ? len : dn);
      });
    }
  }
}
std::vector<uint8_t> Chip::io(uint32_t cmd, const void *in, size_t nin, size_t nout) {
  const uint32_t idx = _idx, oui = 0x001018, sub = 1;
  const uint32_t hdr[5] = {cmd, uint32_t(nin > nout ? nin : nout), 20, 0, 0};
  std::vector<uint8_t> d; put(d, hdr, 20); put(d, in, nin);
  std::vector<uint8_t> b; attr(b, 3, &idx, 4); attr(b, 195, &oui, 4); attr(b, 196, &sub, 4); attr(b, 197, d.data(), d.size());
  return req(103, b, 0);
}
void Chip::setvar(const char *name, uint32_t v) {
  std::vector<uint8_t> d; put(d, name, strlen(name) + 1); put(d, &v, 4); io(263, d.data(), d.size(), d.size());
}
void Chip::prepare() {
  if (s_stuck) fail("The wifi chip is stuck. Restart the Switch.");
  uint32_t z = 0;
  std::vector<uint8_t> m;
  try { m = io(0x710, &z, 4, 4); } catch (const std::system_error &) {}
  if (m.size() < 4 || memcmp(m.data(), "FPV3", 4)) fail("the FPV firmware is not loaded");
  io(2, &z, 4, 4); 
 setvar("mpc", 0); io(86, &z, 4, 4);
  // The firmware's own once-a-second round ends its power-up, which undoes quiet() and a tuning made before.
  open_map(); if (_map) usleep(2200000);      // tune() makes it quiet
  if (!_map) usleep(200000); const auto g = io(0x716, &kKey, 4, 52); uint32_t st = 1; if (g.size() == 52) memcpy(&st, &g[4], 4);
  if (st) fail("gain read failed, status " + std::to_string(st)); memcpy(_g0, &g[8], 14);
}
bool Chip::tune(int mhz) {
  struct { uint32_t key; uint16_t mhz, flags; } q{kKey, uint16_t(mhz), 0};
  const auto r = io(0x718, &q, sizeof q, 36); uint32_t v[2]; if (r.size() < 36) fail("short tune reply");
  memcpy(v, r.data(), 8); if (v[1] == 9) return false; if (v[0] != kKey || v[1]) fail("tuning refused, status " + std::to_string(v[1]));
  if (_map) { _held = false; quiet(mhz != 0); _odd = 99; }      // tuning ends the quiet; map the buffers anew
  _rate = 1; _fine = 1; _probe = true; Piece p; try { capture(0, 64, 0, -1, p); } catch (...) { _probe = false; throw; } _probe = false;      // learns the rate
  return true;
}
unsigned Chip::chanspec() {
  uint32_t z = 0; const auto r = io(0x711, &z, 4, 24);
  if (r.size() < 24) fail("short reply");
  uint16_t c; memcpy(&c, &r[20], 2); return c;
}
static constexpr int kLimit = 95;      // resampler ratio, 1/32: 2.97
static constexpr int kHalf = 8;        // taps on each side
// out[i] = in at kHalf + i * step
static void interpolate(const std::vector<cf> &in, double step, int n, std::vector<cf> &out) {
  constexpr int P = 256, T = 2 * kHalf; static float h[P + 1][T];
  static const bool once = [] { for (int p = 0; p <= P; p++) { double s = 0, v[T]; for (int k = 0; k < T; k++) { const double u = k - (kHalf - 1) - double(p) / P, w = u / kHalf; v[k] = (std::abs(u) < 1e-9 ? 1 : std::sin(M_PI * u) / (M_PI * u)) * (std::abs(w) >= 1 ? 0 : .5 + .5 * std::cos(M_PI * w)); s += v[k]; } for (int k = 0; k < T; k++) h[p][k] = float(v[k] / s); } return true; }(); (void)once;
  out.resize(n); const float *q = reinterpret_cast<const float *>(in.data());
  for (int i = 0; i < n; i++) {
    const double a = kHalf + i * step; const int b = int(a); const float *c = h[int((a - b) * P + .5)], *z = q + 2 * (b - (kHalf - 1)); float re = 0, im = 0;
    for (int k = 0; k < T; k++) { re += c[k] * z[2 * k]; im += c[k] * z[2 * k + 1]; }
    out[i] = cf(re, im);
  }
}
double Chip::earliest() const { return now_s() * 1e6 + _lead; }
void Chip::capture(int core, int ns, int cut, double when, Piece &out, double *late) {
  // Where half the normal rate would stall the chip it samples a little faster; that is then interpolated to 20 MS/s.
  const bool even = !_probe && _rate > 1.0005; const int nr = ((even ? int(std::ceil(ns * _rate)) + 2 * kHalf + 1 : ns) + 1) & ~1; const double skip = even ? kHalf / (20 * _rate) : 0;
#pragma pack(push, 1)
  struct { uint32_t key, start, count; uint16_t timeout, core, r19f, r467, r474, r178, flags; uint8_t gains[14]; uint32_t rstart; uint16_t n; uint8_t step, shift; uint32_t when; uint8_t cap, at, slow, limit; }
      q{kKey, 0, uint32_t(slow == 4 ? nr : 2 * nr), 400, uint16_t(core), 0x40, 1, 0, 0, 1, {}, 0, 0, uint8_t(slow == 4 ? 3 : 2), 4, 0, 1, 0, uint8_t(slow), uint8_t(slow == 4 ? kLimit : 0)};
#pragma pack(pop)
  static_assert(sizeof q == 56);
  if (cut > 0) { gains(cut, q.gains); q.flags = 2; }
  const bool at = when >= 0 && _have_t; if (at) q.at = 1, q.when = uint32_t(int64_t(when - skip - _t_hi)) + _t_last;
  const cf dc = core ? cf(-1, 8) : cf(-14, -28); const int per = std::min(4080, ((nr + (nr + 4079) / 4080 - 1) / ((nr + 4079) / 4080) + 1) & ~1); auto &dst = even ? _raw : out.x; dst.resize(nr); out.core = core; int clip = 0; const double sent = now_s() * 1e6;
  for (int i = 0; i < nr;) {
    q.n = uint16_t(std::min(per, nr - i)); q.rstart = (slow == 4 ? 1 : 2) * i; q.cap = i == 0;
    const auto r = io(0x717, &q, sizeof q, 32 + 2 * q.n); uint32_t v[8];
    if (r.size() != size_t(32 + 2 * q.n)) fail("short reply"); memcpy(v, r.data(), 32);
    if (v[0] != kKey || v[1] || v[5] != q.n) fail("capture failed, status " + std::to_string(v[1]));
    if (!i) {
      if (_have_t) _t_hi += uint32_t(v[2] - _t_last); else _have_t = true, _t_hi = 0;
      _t_last = v[2]; out.t = _t_hi; out.took = int(v[3] - v[2]); out.bad = !_probe && slow == 4 && out.took < nr / (20 * _rate) - 6; /* those end early; polling adds up to 10 */ const double l = at ? int32_t(v[2] - q.when) : 1e9, lead = out.t - sent;
      if (_probe && slow == 4) { const double r = (v[7] >> 16) / 16384.0; if (r > 1) _rate = std::max(1.0, 2 * r / (kLimit / 32.0)); if (getenv("SWRX_RATE")) fprintf(stderr, "samples %.4f MHz\n", 20 * _rate); }
      if (late) *late = l;
      if (out.bad) { out.x.clear(); out.clipped = 0; return; }
// Started at once, because the time had passed or was too far off: that shows the true lead. Else creep closer.
      if (l < -2) _lead = lead + 10; else if (l > 1.5) _lead = std::abs(lead - _lead) > 1000 ? lead + 10 : std::max(_lead, _lead + .3 * (lead + 10 - _lead)); else _lead -= .5;
    }
    auto *p = reinterpret_cast<const int8_t *>(&r[32]);
    const int g1 = slow == 4 ? 1 : 0;      // step 3 sends pairs: I0 I1 Q0 Q1
    for (int k = 0; k < q.n; k++) { const int j = g1 ? 2 * (k & ~1) + (k & 1) : 2 * k, a = p[j], b = p[j + 1 + g1]; clip += a == 127 || a == -128 || b == 127 || b == -128; dst[i + k] = cf(a * 16.f + 8, b * 16.f + 8) - dc; }
    i += q.n;
  }
  if (!even) out.x.resize(ns);
  out.clipped = double(clip) / nr;
  if (even) { out.t += skip; interpolate(_raw, _rate, ns, out.x); }
}

void Chip::gains(int cut, uint8_t *o) const { memcpy(o, _g0, 14); for (int c = 0; c < 2; c++) for (int k = std::min(cut, kMaxCut), i = 0; k > 0; k--, i++) { uint8_t *g = o + 7 * c; if (g[4] > 1 && i < 5) g[4]--; else if (g[2]) g[2]--; } }

// ---- straight into memory (notes/11) ----
namespace {
constexpr int kFirst = 104, kEnd = 736; inline int word_of(int buffer) { return 0x5000 + 128 * buffer; }
#pragma pack(push, 1)
struct StreamReq { uint32_t key, op, total, host, hint, round, when0, floor;
  uint32_t k2, start, count; uint16_t timeout, core, r19f, r467, r474, r178, flags; uint8_t gains[14]; uint32_t rstart; uint16_t n; uint8_t step, shift; uint32_t when; uint8_t cap, at, slow, limit; uint32_t more; struct { uint32_t start, count, when, host; } m[3]; };
#pragma pack(pop)
static_assert(sizeof(StreamReq) == 140);
constexpr int kSlot = 128 << 10, kSub = 14600;             // a following piece: longer, and the recorder catches up
}
void Chip::open_map() {
  if (_map || getenv("SWRX_NO_DMA")) return;
  _mfd = open("/dev/swdma", O_RDWR | O_CLOEXEC); if (_mfd < 0) return;
  char b[64] = {}; if (read(_mfd, b, 63) <= 0) return;
  _bus = uint32_t(strtoul(b, nullptr, 16));
  void *m = mmap(nullptr, 4 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, _mfd, 0); if (m == MAP_FAILED || !_bus) return;
  _map = static_cast<const uint8_t *>(m); _known = false;
  // The chip's RAM, read only: there the firmware notes how far a recording is.
  if (getenv("SWRX_EARLY") && !atoi(getenv("SWRX_EARLY"))) return;
  char ifn[IF_NAMESIZE] = {}; if (!if_indextoname(unsigned(_idx), ifn)) return;
  const int f = open(("/sys/class/net/" + std::string(ifn) + "/device/resource2").c_str(), O_RDONLY | O_CLOEXEC | O_SYNC); if (f < 0) return;
  constexpr long kReply = 0x2110A0 + 1628; void *q = mmap(nullptr, 8192, PROT_READ, MAP_SHARED, f, kReply & ~4095L); close(f); if (q == MAP_FAILED) return;
  _ram = static_cast<const volatile uint32_t *>(q) + (kReply & 4095) / 4; _fth = std::thread([this] { follow(); });
}
void Chip::quiet(bool on) {
  if (_held == on || s_stuck) return;
  uint32_t q[35] = {kKey, on ? 13u : 12u}, v[4] = {0, 1, 0, 0}; for (int i = 0; i < 40 && v[1]; i++) { if (i) usleep(5000); const auto r = io(0x719, q, sizeof q, 256); if (r.size() >= 16) memcpy(v, r.data(), 16); }
  if (v[1]) fail("quiet: status " + std::to_string(v[1])); _held = on;
}
// In which order the packet buffers are handed out: a fixed round, mostly rising. Some belong to others for good.
void Chip::map_buffers() {
  std::vector<int> o; StreamReq q{}; q.key = q.k2 = kKey; q.op = 11; q.total = 128; q.host = _bus; q.floor = uint32_t(word_of(kFirst)); q.hint = 1; int at = -1, lap = 0; const double t0 = now_s();
  for (int i = 0; i < 40; i++) {
    _round = (_round + 1) & 255; q.round = uint32_t(_round) | 0x200; const auto r = io(0x719, &q, sizeof q, 256); uint32_t v[27]; uint16_t b[64]; if (r.size() < sizeof v + sizeof b) fail("short map reply"); memcpy(v, r.data(), sizeof v); memcpy(b, &r[sizeof v], sizeof b);
    if (v[0] != kKey || v[1]) fail("mapping refused, status " + std::to_string(v[1])); if (v[2] >= 2 && !v[3]) s_stuck = true, fail("the chip's receive engine is stuck");
    const int word = int(v[7]); if (v[2] < 2 || !word || v[8] != 128) { o.clear(); at = -1; continue; }
    if (at < 0) at = word % 128; else at += 60 * 125 + 42;
    if (at % 128 != word % 128) { o.clear(); at = word % 128; }
    for (int k = 0; k < 60; k++) { const size_t p = size_t(at / 128 + k); if (o.size() <= p) o.resize(p + 1, 0); if (!b[k]) continue; if (o[p] && o[p] != b[k]) { o.clear(); at = -1; break; } o[p] = b[k]; }
    if (at < 0) continue;
    // the same 40 buffers again: one round
    lap = 0; for (size_t p = 300; p + 48 < o.size() && !lap; p++) { bool same = true; for (size_t k = 0; k < 40 && same; k++) same = !o[4 + k] || !o[p + 4 + k] || o[4 + k] == o[p + 4 + k]; if (same) lap = int(p); }
    if (lap && int(o.size()) >= 2 * lap - 60) break;
  }
  if (!lap) fail("no order in the packet memory");
  _buf.assign(size_t(lap), 0); for (size_t i = 0; i < o.size(); i++) if (o[i]) _buf[i % size_t(lap)] = o[i];
  // Buffers at a joint of two pieces can go unseen: they lie between their neighbours.
  int un = 0, turns = 0; for (int i = 0; i < lap; i++) if (!_buf[size_t(i)]) un++, _buf[size_t(i)] = _buf[size_t((i + lap - 1) % lap)] + 1;
  std::string h; for (int i = 1; i < lap; i++) if (_buf[size_t(i)] != _buf[size_t(i - 1)] + 1) { turns++; if (h.size() < 400) h += " " + std::to_string(_buf[size_t(i - 1)]) + ">" + std::to_string(_buf[size_t(i)]); }
  _runs.clear(); int s0 = 0; for (int i = 0; i < lap && !s0; i++) if (_buf[size_t(i)] != _buf[size_t((i + lap - 1) % lap)] + 1) s0 = i + 1;
  for (int i = 0; i < lap; i++) { const int b = _buf[size_t((std::max(0, s0 - 1) + i) % lap)]; if (!_runs.empty() && _runs.back().second + 1 == b) _runs.back().second = b; else _runs.push_back({b, b}); }
  fprintf(stderr, "packet buffers: round of %d, unseen %d, jumps %d:%s (%.0f ms)\n", lap, un, turns, h.c_str(), (now_s() - t0) * 1e3); _known = false; _odd = 0;
}
// Words from place `at` on that the recorder, which knows no jumps back, and our packets have in common.
int Chip::run(int at, Raw *o) const {
  const int lap = int(_buf.size()), b0 = _buf[size_t(at / 128)]; if (o) o->holes = 0; int k = 0, holes = 0;
  for (int i = at / 128 + 1; k < 130; i++, k++) { const int a = _buf[size_t((i - 1) % lap)], n = _buf[size_t(i % lap)] - a - 1; if (n < 0 || n > 12 || (n && holes == 6)) return (a + 1 - b0) * 128 - at % 128;
    if (n) { if (o) o->hole_at[holes] = (a + 1 - b0) * 128 - at % 128, o->hole[holes] = 128 * n, o->holes = holes + 1; holes++; } }
  return 1 << 20;
}
int Chip::stream(int core, int cut, int more, const Plan &plan, const Taken &taken, Raw *out) {
  if (_buf.empty() || _odd > 12) map_buffers();
  StreamReq q{}; const int nb = int(_buf.size()), lap = nb * 128; const double mhz = 20 * _rate;
  q.key = q.k2 = kKey; q.op = 11; q.total = 256; q.floor = uint32_t(word_of(kFirst)); _round = (_round + 1) & 255; q.round = uint32_t(_round);
  auto slot = [&] { _slot = (_slot + 1) % kSlots; return _slot; }; auto phys = [&](int v) { return word_of(_buf[size_t(v / 128)]) + v % 128; };
  auto tsf = [&](double t) { const uint32_t w = uint32_t(int64_t(std::llround(t - _t_hi))) + _t_last; return w ? w : 1u; };
  // How much of the packets' way from v on the recorder can follow.
  auto room = [&](int v, int most) { return std::min({most, run(v, nullptr), 0x1BFF0 - phys(v)}); };
  const double host0 = now_s() * 1e6; double t = host0 + _call + _first; int slots[4], at_v[4], len[4] = {}; double want[4] = {-1, -1, -1, -1}; int subs = 0;
  slots[0] = slot(); q.host = _bus + uint32_t(slots[0] * kSlot); bool pass = false;
  if (_known) {
    q.hint = uint32_t(phys(_v)); len[0] = room(_v, 15172);
    if (len[0] < 5200) { pass = true; len[0] = 0; q.hint = 1; q.total = 128; for (int i = 1; i < 4 && room((_v + 7542 + (i - 1) * 7680) % lap, 15172) < 5200; i++) q.total += 128; t += 2.6 * q.total - 100; }     // too broken up here: only pass through
    else if (_have_t) { want[0] = plan(t, len[0] / mhz); if (want[0] >= 0) q.when0 = tsf(want[0]), t = want[0]; t += len[0] / mhz + _gap; }
    int v = (_v + 60 * (int(q.total) - 3) + 7) % lap;
    for (; subs < more; subs++) {
      auto &m = q.m[subs]; const int i = subs + 1; at_v[i] = v; slots[i] = slot(); m.host = _bus + uint32_t(slots[i] * kSlot); m.start = uint32_t(phys(v)); len[i] = room(v, kSub);
      if (len[i] < 5200) { len[i] = 0; t += 330; v = (v + 60 * 127 + 7) % lap; continue; }
      m.count = uint32_t(len[i]); if (_have_t) { want[i] = plan(t, len[i] / mhz); if (want[i] >= 0) m.when = tsf(want[i]), t = want[i]; } t += len[i] / mhz + _gap; v = (v + 60 * 255 + 7) % lap;
    }
  }
  q.more = uint32_t(subs);
  q.timeout = 400; q.core = uint16_t(core); q.r19f = 0x40; q.r467 = 1; q.step = 3; q.shift = 4; q.slow = 4; q.limit = kLimit;
  if (cut > 0) { gains(cut, q.gains); q.flags = 2; }
  const auto r = io(0x719, &q, sizeof q, 256); uint32_t v[27 + 12]; if (r.size() < sizeof v) fail("short stream reply"); memcpy(v, r.data(), sizeof v);
  if (v[0] != kKey || v[1]) fail("stream refused, status " + std::to_string(v[1]));
  static const bool log = getenv("SWRX_CALLS"); static double tp = 0; static int nl = 0;
  if (log && nl++ < 3000) { fprintf(stderr, "C gap %.2f call %.2f | hint %x found %x v %d | stage %u rec %d late %u lead %d | t %u %u %u %u %u %u %u |", (host0 - tp) * 1e-3, now_s() * 1e3 - host0 * 1e-3, q.hint, v[7], _known ? _v : -1, v[2], v[4] ? int(v[6] - v[4]) : 0, v[10], int(v[11]), v[12], v[13], v[15], v[16], v[17], v[18], v[19]); for (int i = 0; i < subs; i++) { const uint32_t *m = v + 27 + 4 * i; fprintf(stderr, " [%d on %u rec %d late %u ok %u]", len[i + 1], m[0], m[3] ? int(m[1] - q.m[i].start) : 0, m[2], m[3]); } fputc(10, stderr); }
  tp = now_s() * 1e6;
  if (v[2] >= 2 && !v[3]) s_stuck = true, fail("the chip's receive engine is stuck");        // frames left behind: nothing more may be asked of it
  if (v[2] < 2) { _known = false; usleep(500); return 0; }
  if (!(v[25] >> 16)) { fprintf(stderr, "the chip started its radio again\n"); _held = false; quiet(true); fail("The chip lost the frequency"); }
  const int word = int(v[7]), b = word ? (word - 0x5000) / 128 : 0; int at = -1;
  if (pass) at = _v; else if (word) { const int from = _known ? _v / 128 : 0; for (int i = 0; i < nb && at < 0; i++) if (_buf[size_t((from + i) % nb)] == b) at = (from + i) % nb * 128 + word % 128; }
  if (_known && at != _v) _odd++; else if (_odd && _round % 64 == 0) _odd--;
  if (_have_t) _t_hi += uint32_t(v[26] - _t_last); else _have_t = true, _t_hi = 0;
  _t_last = v[26]; { const double c = _t_hi - host0; _call = std::abs(c - _call) > 2000 ? c : _call + .1 * (c - _call); }
  if (at < 0) { if (_known) _odd = 99; _known = false; return 0; }
  int n = 0, next = (at + 60 * (int(v[8]) - 3) + 7) % lap;
  auto note = [&](int i, double on, double &est) {       // was it in time? Ask for a little earlier next time, or later
    if (want[i] < 0) return; const double l = on - want[i]; if (l > 1.5) late_n++, late_us += l, est += std::min(60., l * .5); else est = std::max(200., est - .5); };
  auto give = [&](int i, int v0, double on, int got, int skip, int most) {
    if (got < 5200) return; Raw &o = out[n]; o.slot = slots[i]; o.skip = skip; o.words = std::min(got, most); o.t = _t_hi + on; o.core = core; o.cut = cut; o.rate = _rate; o.words = std::min(o.words, run(v0, &o)); if (o.words < 5200) return; n++; taken(o.t, o.words / mhz); };
  if (!pass) { note(0, _t_hi + v[15], _first); give(0, at, v[15], v[4] ? int(v[6]) - int(v[4]) : 0, 2, 60 * (int(v[8]) - 3) - 8); }
  bool cutoff = v[10] != 0;
  for (int i = 0; i < subs && !cutoff; i++) {
    const uint32_t *m = v + 27 + 4 * i; if (!m[0]) { cutoff = true; break; }
    if (len[i + 1] && !m[3]) _odd++;
    if (len[i + 1] && m[3]) { note(i + 1, _t_hi + m[0], _gap); give(i + 1, at_v[i + 1], m[0], int(m[1] - q.m[i].start), 0, 60 * 255 - 8); }
    next = (next + (len[i + 1] ? 60 * 255 + 7 : 60 * 127 + 7)) % lap; cutoff = m[2] != 0;
  }
  _known = true; _v = (next + 35) % lap;                 // five short frames open the next command
  return n;
}
constexpr uint32_t kMark = 0x5A17C0DE; constexpr int kMarkWord = 20;
// The pieces of a recording that can be had now: turns, ev: as the firmware notes them; done: all of it is there.
int Chip::cut_up(const Shot &s, Cut &c, uint32_t turns, const uint32_t *ev, bool done, Raw *out, int room) const {
  constexpr int kPart = 27500, kOver = 1400;                // three to a round of the packet buffers; a line and what drawing it needs on both sides: 67 us
  const int end = 30 * (s.frames - 3) - 8, ne = int(std::min(turns, 14u)); int n = 0;
  while (c.seg < ne && n < room) {
    const int a = int(ev[c.seg] >> 15) << 2; const bool known = c.seg + 1 < ne || turns > 14, over = known || done;
    const int got = std::min(known ? int(ev[14 + c.seg]) : end, end) - a - 2, left = got - c.b;
    if (left < 1500) { if (!over) break; c.seg++; c.b = 0; continue; }
    const int len = left <= kPart ? left : left < 2 * kPart - kOver ? (left + kOver) / 2 : kPart, at = a + c.b;
    if (!done && long(at + len) + 2 > c.avail) break;
    Raw &o = out[n++]; o = Raw(); o.turn = s.turn; o.at = s.base + long(2 + at / 30) * 128; o.off = at % 30; o.words = len; o.t = s.t0 + (ev[c.seg] & 0x7FFF) + c.b / s.mhz; o.core = s.core; o.cut = s.cut; o.rate = s.rate; (*s.taken)(o.t, len / s.mhz);
    if (len == left) { c.seg++; c.b = 0; } else c.b += len - kOver;
  }
  return n;
}
void Chip::follow() {
  { sched_param sp{}; sp.sched_priority = 4; pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp); }
  std::unique_lock<std::mutex> l(_fm);
  while (!_fstop) {
    if (!_run) { _fcv.wait(l); continue; }
    const Shot &s = _shot; Cut &c = _cut;
    // First what has arrived, then the notes: they are then at least as new.
    for (int f; (f = mark_at(c.seen, s.frames)), c.avail < 30L * (s.frames - 3) && *reinterpret_cast<const volatile uint32_t *>(_map + s.base + long(f) * 128 + 4 * kMarkWord) != kMark; c.seen++) c.avail = 30L * (f - 1);
    if (c.avail > 0) {
      __sync_synchronize(); const uint32_t tsf = _ram[26], stage = _ram[2], turns = _ram[21];
      if (tsf && tsf != s.last && tsf != ~0u && stage == 4 && turns >= 1 && turns <= 28) {
        uint32_t ev[32] = {}; const uint32_t m = std::min(turns, 14u); for (uint32_t i = uint32_t(c.seg); i < m; i++) { ev[i] = _ram[27 + i]; if (i + 1 < m || turns > 14) ev[14 + i] = _ram[27 + 14 + i]; }
        Shot q = s; q.t0 += uint32_t(tsf - s.last); Raw o[8]; const int n = cut_up(q, c, turns, ev, false, o, 8);
        for (int i = 0; i < n; i++) { _piece(o[i]); early++; }
      }
    }
    l.unlock(); usleep(250); l.lock();
  }
}
static double s_io0 = 0, s_io1 = 0, s_chip = 0, s_over = 0;      // for SWRX_LATE: the last command's begin and end here, its length on the chip, how much too long the sleep before it was
int Chip::long_stream(int core, int cut, int most, const Field &field, const Plan &plan, const Taken &taken, Raw *out) {
  constexpr long kMap = 4 << 20, kPass = 64 << 10;         // the last part of the memory is for frames nobody looks at
  most = std::clamp(most, 512, 10752) & ~127;                 // the firmware takes multiples of 128 only
  if (_buf.empty() || _odd > 12) map_buffers();
  if (!_known || _runs.size() > 5) return stream(core, cut, _runs.size() > 5 ? 3 : 0, plan, taken, out);
  const int lap = int(_buf.size()) * 128; const int w0 = word_of(_buf[size_t(_v / 128)]) + _v % 128; const double rate = _rate * _fine, mhz = 20 * rate;
  int k = -1; for (size_t i = 0; i < _runs.size(); i++) if (w0 >= word_of(_runs[i].first) && w0 < word_of(_runs[i].second + 1)) k = int(i);
  if (k < 0) { _odd = 99; _known = false; return 0; }
  const bool pass = word_of(_runs[size_t(k)].second + 1) - w0 < 2100;         // too little left of this run to start in
  StreamReq q{}; q.key = q.k2 = kKey; q.floor = uint32_t(word_of(kFirst)); _round = (_round + 1) & 255; q.round = uint32_t(_round);
  q.timeout = 400; q.core = uint16_t(core); q.r19f = 0x40; q.r467 = 1; q.step = 3; q.shift = 4; q.slow = 4; q.limit = kLimit;
  if (cut > 0) { gains(cut, q.gains); q.flags = 2; }
  const int slots = int((kMap - kPass) / (long(most) * 128)); const long base = long(_lslot = (_lslot + 1) % slots) * most * 128;
  int frames = most; double want = -1;
  if (!pass && _have_t) {
    const double e = now_s() * 1e6 + _call + _lfirst; const Span f = field(e); want = f.start;
    if (static const bool lg = getenv("SWRX_LATE"); lg) {       // which fields lose their top, and what came before
      static int pf = 0, pp = 0, pc = 0; static int64_t k = 0; const double in = now_s() * 1e6; k++;
      if (want < 0) fprintf(stderr, "LATE %lld left %.0f core %d was %d fast %d pass %d | last: overslept %.0f, command took %.0f, on the chip %.0f, since its end %.0f = unpacked %.0f pushed %.0f logged %.0f clock %.0f rest %.0f\n", (long long)k, f.us, core, pc, long_fast - pf, long_pass - pp, s_over, s_io1 - s_io0, s_chip, in - s_io1, mark[0] - s_io1, mark[1] - mark[0], mark[2] - mark[1], mark[3] - mark[2], in - mark[3]);
      if (want < 0) pf = long_fast, pp = long_pass; pc = core; } frames = std::clamp((int((std::max(0., f.us) + 40) * mhz / 30) + 4 + 127) & ~127, 512, most);
    if (f.sync >= 0) {                                      // the recorder's breaks: from 0.9 us after a sync's start, for some 3 us
      const double c = f.sync + .9, us = std::floor(c - _t_hi); uint32_t *rr = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(&q) + offsetof(StreamReq, m)) + 10;
      rr[0] = uint32_t(int64_t(us)) + _t_last; rr[1] = uint32_t((c - _t_hi - us) * 1024) << 17 | uint32_t(std::lround(f.line * 1024)); q.when = uint32_t(1024 / mhz * 65536); q.rstart = uint32_t(mhz * 1024);
    }
    if (want >= 0) { const double w = want - e - 300; s_over = 0; if (w > 0) { const double a = now_s() * 1e6; usleep(useconds_t(std::min(w, 20000.))); s_over = now_s() * 1e6 - a - w; } const uint32_t tw = uint32_t(int64_t(std::llround(want - _t_hi))) + _t_last; q.when0 = tw ? tw : 1u; }
  }
  // The next recording must not begin with too little left of a run: that costs a command of its own, and the top rows. A bit longer, then.
  auto bad = [&](int fr) {
    const int v = (_v + 30 * (fr - 3) + 7 + 35) % lap, w = word_of(_buf[size_t(v / 128)]) + v % 128;
    for (const auto &u : _runs) if (w >= word_of(u.first) && w < word_of(u.second + 1)) return word_of(u.second + 1) - w < 2100;
    return true;
  };
  static_assert((kMap - kPass) / (10752L * 128) == 3);
  if (!pass && bad(frames)) { if (frames + 128 <= most && !bad(frames + 128)) frames += 128; else if (frames >= 640 && !bad(frames - 128)) frames -= 128; }
  if (pass) { long_pass++; q.op = 11; q.total = 128; q.hint = 1; q.host = _bus + uint32_t(kMap - kPass); }
  else {
    q.op = 15; q.total = uint32_t(frames); q.hint = uint32_t(w0); q.host = _bus + uint32_t(base); q.round |= 1u << 24 | (2u | 1u << 3) << 16;     // the DMA fetches ahead
    q.more = uint32_t(_runs.size()); uint32_t *rr = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(&q) + offsetof(StreamReq, m));
    for (size_t i = 0; i < _runs.size(); i++) { const auto &u = _runs[(size_t(k) + i) % _runs.size()]; rr[2 * i] = uint32_t(word_of(u.first)); rr[2 * i + 1] = uint32_t((u.second - u.first + 1) * 128); }
  }
  if (!pass) _lturn++;
  Shot shot; shot.base = base; shot.frames = frames; shot.core = core; shot.cut = cut; shot.rate = rate; shot.mhz = mhz; shot.t0 = _t_hi; shot.last = _t_last; shot.turn = _lturn; shot.taken = &taken;
  // Before the chip starts, a mark in every 64th frame; it is gone once the frame has arrived.
  struct Follow { Chip &c; bool on = false; void stop() { if (on) { std::lock_guard<std::mutex> l(c._fm); c._run = false; on = false; } } ~Follow() { stop(); } } fo{*this};
  if (!pass && _ram && _piece && _have_t) {
    for (int k = 0;; k++) { const int f = mark_at(k, frames); *reinterpret_cast<volatile uint32_t *>(const_cast<uint8_t *>(_map) + base + long(f) * 128 + 4 * kMarkWord) = kMark; if (f == frames - 2) break; }
    __sync_synchronize(); std::lock_guard<std::mutex> l(_fm); _shot = shot; _cut = Cut(); _run = fo.on = true; _fcv.notify_all();
  } else { std::lock_guard<std::mutex> l(_fm); _cut = Cut(); }
  const double host0 = now_s() * 1e6; const auto r = io(0x719, &q, sizeof q, 256); fo.stop(); s_io0 = host0; s_io1 = now_s() * 1e6; uint32_t v[27], ev[32]; if (r.size() < sizeof v + sizeof ev) fail("short stream reply"); memcpy(v, r.data(), sizeof v); memcpy(ev, &r[sizeof v], sizeof ev); s_chip = v[19];
  if (v[0] != kKey || v[1]) fail("stream refused, status " + std::to_string(v[1]));
  if (v[2] >= 2 && !v[3]) { std::string h; for (int i = 1; i < 27; i++) h += " " + std::to_string(v[i]); fprintf(stderr, "stuck: asked %d frames, gave up at %u; reply%s\n", frames, ev[31], h.c_str()); s_stuck = true; fail("the chip's receive engine is stuck"); }
  if (v[2] < 2) { _known = false; usleep(500); return 0; }
  if (!(v[25] >> 16)) { fprintf(stderr, "the chip started its radio again\n"); _held = false; quiet(true); fail("The chip lost the frequency"); }
  if (_have_t) _t_hi += uint32_t(v[26] - _t_last); else _have_t = true, _t_hi = 0;
  _t_last = v[26]; { const double c = _t_hi - host0; _call = std::abs(c - _call) > 2000 ? c : _call + .1 * (c - _call); }
  if (pass) { _v = (_v + 60 * 125 + 7 + 35) % lap; return 0; }
  if (int(v[7]) != w0) { _odd += 4; _known = false; return 0; }          // somebody else took buffers: the firmware recorded nothing. Find the place again
  if (_odd && _round % 64 == 0) _odd--;
  if (ev[31]) frames = int(ev[31]);                         // too fast: given up after so many
  _v = (_v + 30 * (frames - 3) + 7 + 35) % lap; if (ev[31]) { long_fast++; return 0; }
  long_stalls += int(v[10]);
  if (static const bool lg = getenv("SWRX_RATE"); lg && v[10] && _round % 4 == 0) { std::string h; for (uint32_t i = 0; i < std::min(v[21], 12u); i++) h += " " + std::to_string(ev[i] >> 15 << 2) + "@" + std::to_string(ev[i] & 0x7FFF); fprintf(stderr, "stalls %u lead %d of %d frames, starts %u, hint %x run ends %x, t %u %u %u %u %u:%s\n", v[10], int(v[11]), frames, v[21], w0, word_of(_runs[size_t(k)].second + 1), v[12], v[13], v[14], v[15], v[16], h.c_str()); }
  long_n++; if (want >= 0 && v[21]) { const double l = _t_hi + (ev[0] & 0x7FFF) - want; if (l > 8) long_late++; }
  if (want < 0 && v[21]) _lfirst += .1 * ((ev[0] & 0x7FFF) - _lfirst);            // us from the command to the recorder's start: always the same if it need not wait
  if (static const bool lg = getenv("SWRX_FIELDS"); lg && long_n % 60 < 2) { std::string h; for (uint32_t i = 0; i < std::min(v[21], 28u); i++) h += " " + std::to_string(ev[i] >> 15 << 2) + "@" + std::to_string(ev[i] & 0x7FFF); fprintf(stderr, "F %d frames, %u starts, v6 %u, t %u %u, hint %x:%s\n", frames, v[21], v[6], v[15], v[16], w0, h.c_str()); }
  const int end = 30 * (frames - 3) - 8, ne = int(std::min(v[21], 14u));
  for (int i = 0; i < ne; i++) long_us += std::max(0, std::min(i + 1 < ne || v[21] > 14 ? int(ev[14 + i]) : end, end) - (int(ev[i] >> 15) << 2) - 2) / mhz;
  shot.frames = frames; shot.t0 = _t_hi; return cut_up(shot, _cut, v[21], ev, true, out, kLongPieces);
}
void Chip::unpack(const Raw &r, Piece &out, bool as_sampled) const {
  static thread_local std::vector<int16_t> w; static thread_local std::vector<cf> raw;
  const bool one = r.at >= 0; const int fr = one ? 0 : (r.off + r.words + 59) / 60; w.resize(size_t(fr) * 128);
  if (!one) memcpy(w.data(), _map + long(r.slot) * kSlot + r.skip * 256, size_t(fr) * 256);       // out of uncached memory in one go; a command's first two frames are short ones
  const cf dc = r.core ? cf(-1, 8) : cf(-14, -28); const bool even = !as_sampled && r.rate > 1.0005; auto &x = even ? raw : out.x; int clip = 0;
  static thread_local std::vector<cf> y; y.resize(size_t(fr) * 60);
  if (one) {                                                // frames of 30 samples, 32 words apart; the first word of each is damaged on the way
    const int m = (r.off + r.words + 29) / 30; w.resize(size_t(m) * 64); memcpy(w.data(), _map + r.at, size_t(m) * 128); y.resize(size_t(m) * 30);
    const float re = dc.real(), im = dc.imag();
    for (int f = 0; f < m; f++) { const int16_t *p = &w[size_t(f) * 64]; float *o = reinterpret_cast<float *>(&y[size_t(f) * 30]); for (int k = 2; k < 60; k += 2) { o[k] = p[k] - re; o[k + 1] = p[k + 1] - im; } int c = 0; for (int k = 2; k < 60; k++) c += p[k] >= 2032 || p[k] <= -2032; clip += c; }
    y[0] = y[1];
    for (size_t i = 30; i < y.size(); i += 30) { cf h = y[i + 1] * std::conj(y[i - 1]); const float a = std::abs(h); h = a > 1 ? std::sqrt(h / a) : cf(1, 0); if ((h * std::conj(y[i - 1] * std::conj(y[i - 2]))).real() < 0) h = -h; y[i] = y[i - 1] * h; }
  }
  for (int f = 0; f < fr; f++) {
    const int16_t *p = &w[size_t(f) * 128]; cf *c = &y[size_t(f) * 60]; float *o = reinterpret_cast<float *>(c);
    for (int k = 0; k < 106; k += 2) { o[k] = p[20 + k] - dc.real(); o[k + 1] = p[21 + k] - dc.imag(); }
    for (int k = 0; k < 14; k += 2) { o[106 + k] = p[k] - dc.real(); o[107 + k] = p[1 + k] - dc.imag(); }
    for (int k = 0; k < 106; k++) clip += p[20 + k] >= 2032 || p[20 + k] <= -2032;
    // The first word of a frame's tail is often damaged on the way. FM: same size, and half the turn from its left to its right neighbour.
    cf h = c[54] * std::conj(c[52]); const float m = std::abs(h); h = m > 1 ? std::sqrt(h / m) : cf(1, 0);
    if ((h * std::conj(c[52] * std::conj(c[51]))).real() < 0) h = -h;
    c[53] = c[52] * h;
  }
  x.resize(size_t(r.words)); int from = r.off, to = 0; const int two = int(std::lround(2 * 63.55556 * 20 * r.rate));
  for (int i = 0; i <= r.holes; i++) {
    const int n = std::min(i < r.holes ? r.hole_at[i] - to : r.words, r.words - to); if (n <= 0) break; std::copy_n(&y[size_t(from)], n, &x[size_t(to)]); from += n; to += n;
    if (i < r.holes) for (int k = 0; k < r.hole[i] && to < r.words; k++, to++) x[size_t(to)] = to >= two ? x[size_t(to - two)] : x[size_t(std::max(0, to - 1))];      // as two lines before
  }
  x.resize(r.words); out.clipped = double(clip) / (2 * r.words); out.core = r.core; out.t = r.t; out.took = int(r.words / 20); out.bad = false;
  if (even) { const int n = int((r.words - 2 * kHalf - 2) / r.rate); out.t += kHalf / (20 * r.rate); interpolate(raw, r.rate, n, out.x); }
}
