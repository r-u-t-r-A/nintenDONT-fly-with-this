#include "chip.h"

#include <vector>
#include <string>
#include <cstdlib>
#include <sstream>
#include <fcntl.h>
#include <linux/netlink.h>
#include <net/if.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <functional>
#include <thread>

namespace rx {

namespace {
constexpr uint32_t KEY = 0x35565046, WORK = 0x2110A0;
constexpr uint32_t REPLY = WORK + 1628, LIVE = WORK + 1876, STARTS = WORK + 1024 + 128;  // static asserts in phase8.c
constexpr uint64_t NB = RING_FRAMES;
constexpr uint32_t MARK = 0x5A17C0DE, MARK_WORD = 20;   // as e40.py and swrx: in every 64th frame, gone once the frame is there
constexpr uint32_t FLOOR = 0x5000 + 128 * 104;
constexpr uint32_t CHUNK = 256;                         // frames copied in one go
constexpr double POLL = .001;                           // s between two looks for new frames: the memory holds 39 ms of them, the list of starts 25
constexpr int MAP_FRAMES = 60 * 125 + 7 + 35;           // words a 128-frame command moves the buffers on
uint32_t W(int b) { return 0x5000 + 128 * uint32_t(b); }
double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void nap(double s) { std::this_thread::sleep_for(std::chrono::duration<double>(s)); }
// what the chip wrote before what we have just seen is seen too
void seen() {
#ifdef __aarch64__
  __asm__ volatile("dmb oshld" ::: "memory");
#else
  std::atomic_thread_fence(std::memory_order_acquire);
#endif
}

// ---- the real machine: nl80211 vendor command of brcmfmac, as swrx/src/chip.cpp ----
void put(std::vector<uint8_t> &b, const void *p, size_t n) { const auto *q = static_cast<const uint8_t *>(p); b.insert(b.end(), q, q + n); }
void attr(std::vector<uint8_t> &b, uint16_t t, const void *p, size_t n) {
  const uint16_t h[2] = {uint16_t(4 + n), t};
  put(b, h, 4), put(b, p, n), b.resize((b.size() + 3) & ~size_t(3));
}
template <class F> void attrs(const uint8_t *p, size_t n, F f) {
  while (n >= 4) {
    uint16_t l, t;
    std::memcpy(&l, p, 2), std::memcpy(&t, p + 2, 2);
    if (l < 4 || l > n) break;
    f(t & 0x3fff, p + 4, size_t(l - 4));
    const size_t a = (l + 3u) & ~3u;
    if (a >= n) break;
    p += a, n -= a;
  }
}

class RealDev : public Dev {
 public:
  explicit RealDev(const std::string &ifname) {
    idx_ = if_nametoindex(ifname.c_str());
    if (!idx_) throw std::runtime_error("no wifi interface " + ifname);
    fd_ = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
    sockaddr_nl a{};
    a.nl_family = AF_NETLINK;
    if (fd_ < 0 || bind(fd_, reinterpret_cast<sockaddr *>(&a), sizeof a)) throw std::runtime_error("netlink socket");
    const timeval tv{6, 0};
    const int buf = 1 << 18;
    setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv), setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf);
    std::vector<uint8_t> b;
    attr(b, 2, "nl80211", 8);
    const auto r = req(3, b, 1);
    attrs(r.data(), r.size(), [&](int t, const uint8_t *p, size_t) { if (t == 1) std::memcpy(&fam_, p, 2); });
    int f = open("/dev/swdma", O_RDWR | O_CLOEXEC);
    char t[48] = {};
    if (f < 0 || read(f, t, sizeof t - 1) <= 0) throw std::runtime_error("no /dev/swdma: is the kernel module loaded, are you root?");
    bus = uint32_t(std::strtoul(t, nullptr, 16));
    void *m = mmap(nullptr, NB * FRAME_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
    if (m == MAP_FAILED) close(f);
    if (m == MAP_FAILED) throw std::runtime_error("cannot map /dev/swdma");
    mem = static_cast<uint8_t *>(m);
    // behind it the same once more, by way of the cache (kmod/swdma.c; an older module refuses)
    m = mmap(nullptr, NB * FRAME_BYTES, PROT_READ, MAP_SHARED, f, NB * FRAME_BYTES);
    close(f);
    if (m != MAP_FAILED) {
      cached = static_cast<const uint8_t *>(m);
      if (!same()) { fprintf(stderr, "chip: the quick way out of the buffer does not give what is in it: the slow one is used\n"); munmap(m, NB * FRAME_BYTES), cached = nullptr; }
    } else fprintf(stderr, "chip: an older swdma module: reading the buffer costs more\n");
    const std::string p = "/sys/class/net/" + ifname + "/device/resource2";
    f = open(p.c_str(), O_RDWR | O_SYNC | O_CLOEXEC);
    m = f < 0 ? MAP_FAILED : mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, f, PAGE);
    if (f >= 0) close(f);
    if (m == MAP_FAILED) throw std::runtime_error("cannot map " + p);
    ram = static_cast<volatile uint32_t *>(m);
  }
  ~RealDev() override { if (ram) munmap(const_cast<uint32_t *>(ram), 4096); if (mem) munmap(mem, NB * FRAME_BYTES); if (cached) munmap(const_cast<uint8_t *>(cached), NB * FRAME_BYTES); if (fd_ >= 0) close(fd_); }
  std::vector<uint8_t> io(uint32_t cmd, const void *in, size_t nin, size_t nout) override {
    const uint32_t oui = 0x001018, sub = 1, hdr[5] = {cmd, uint32_t(std::max(nin, nout)), 20, 0, 0x14E46C77};
    std::vector<uint8_t> d, b;
    put(d, hdr, 20), put(d, in, nin);
    attr(b, 3, &idx_, 4), attr(b, 195, &oui, 4), attr(b, 196, &sub, 4), attr(b, 197, d.data(), d.size());
    return req(103, b, 0);
  }
 private:
  // Before anything is asked of the chip: what is written one way, is it read the other, also when the cache still has the old? In 16 places
  bool same() const {
    for (uint32_t round = 1; round < 4; round++)
      for (size_t k = 0; k < 16; k++) {
        const size_t at = NB * FRAME_BYTES / 16 * k + 4096 * (k % 3), n = 1024;
        auto *w = reinterpret_cast<volatile uint32_t *>(mem + at);
        for (size_t i = 0; i < n; i++) w[i] = uint32_t(at + i) * 2654435761u + round;
        refresh(cached + at, 4 * n);
        const auto *r = reinterpret_cast<const volatile uint32_t *>(cached + at);
        for (size_t i = 0; i < n; i++) if (r[i] != uint32_t(at + i) * 2654435761u + round || w[i] != r[i]) return false;
      }
    return true;
  }
  std::vector<uint8_t> req(uint8_t cmd, const std::vector<uint8_t> &body, uint8_t ver) {
    const uint32_t seq = ++seq_;
    nlmsghdr h{uint32_t(20 + body.size()), fam_, NLM_F_REQUEST | NLM_F_ACK, seq, 0};
    const uint8_t g[4] = {cmd, ver, 0, 0};
    std::vector<uint8_t> m, out;
    put(m, &h, 16), put(m, g, 4), put(m, body.data(), body.size());
    if (send(fd_, m.data(), m.size(), 0) != ssize_t(m.size())) throw Refused(std::string("send: ") + std::strerror(errno), errno);
    for (;;) {
      const ssize_t n = recv(fd_, rx_.data(), rx_.size(), 0);
      if (n < 0) {
        if (errno == EINTR) continue;
        throw Refused("the wifi driver does not answer", EIO);
      }
      for (size_t o = 0; o + 16 <= size_t(n);) {
        std::memcpy(&h, &rx_[o], 16);
        if (h.nlmsg_len < 16 || o + h.nlmsg_len > size_t(n)) break;
        const uint8_t *p = &rx_[o + 16];
        const size_t l = h.nlmsg_len - 16;
        o += (h.nlmsg_len + 3) & ~3u;
        if (h.nlmsg_seq != seq) continue;
        if (h.nlmsg_type == NLMSG_ERROR) {
          int e;
          std::memcpy(&e, p, 4);
          if (e) throw Refused("driver or firmware error " + std::to_string(-e), -e);
          return out;
        }
        if (l < 4) continue;
        if (ver) { put(out, p + 4, l - 4); continue; }
        attrs(p + 4, l - 4, [&](int t, const uint8_t *v, size_t vn) {
          if (t != 197) return;
          const uint8_t *d = nullptr;
          size_t dn = 0;
          uint16_t len = 0;
          attrs(v, vn, [&](int k, const uint8_t *q, size_t qn) { if (k == 2) d = q, dn = qn; else if (k == 1) std::memcpy(&len, q, 2); });
          if (d) put(out, d, std::min<size_t>(len, dn));
        });
      }
    }
  }
  uint32_t idx_ = 0, seq_ = uint32_t(now() * 1000) & 0xFFFFFF;
  uint16_t fam_ = NETLINK_GENERIC;
  int fd_ = -1;
  std::vector<uint8_t> rx_ = std::vector<uint8_t>(1 << 17);
};
}  // namespace

void Dev::refresh(const uint8_t *p, size_t n) {
#ifdef __aarch64__
  // clean and invalidate by address, all the way to the memory; allowed outside the kernel. Nothing is ever written there, so nothing is written back.
  static const size_t line = [] { uint64_t c; __asm__("mrs %0, ctr_el0" : "=r"(c)); return size_t(4) << (c >> 16 & 15); }();
  __asm__ volatile("dsb sy" ::: "memory");
  for (uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1), e = reinterpret_cast<uintptr_t>(p) + n; a < e; a += line) __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
  __asm__ volatile("dsb sy" ::: "memory");
#else
  (void)p, (void)n;
#endif
}

std::unique_ptr<Dev> open_dev(const std::string &ifname) { return std::make_unique<RealDev>(ifname); }

void Chip::say(const std::string &s) const { fprintf(stderr, "chip: %s\n", s.c_str()); }

// The receive filter's width while recording, three digits for its three stages (docs/notes/14): 110, as the firmware has it for 40 MHz.
// The 20 MHz one takes 13 dB off HDZero's outermost carriers. SWRX_FILTER=off: as the firmware has it; off,110: each in turn for 10 s, told
// in the log. In the request's antenna field, which firmware without the filter refuses: only if it said it has one (open()).
static uint16_t filter() {
  static const std::vector<std::string> list = [] {
    std::vector<std::string> v; std::stringstream s(getenv("SWRX_FILTER") ? getenv("SWRX_FILTER") : "");
    for (std::string x; std::getline(s, x, ',');) if (x == "off" || (x.size() == 3 && x.find_first_not_of("01234567") == x.npos)) v.push_back(x);
    if (v.empty()) v.push_back("110");
    return v;
  }();
  static size_t last = 0;
  const size_t i = size_t(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count() / 10) % list.size();
  if (i != last) fprintf(stderr, "filter %s\n", list[i].c_str()), last = i;
  const std::string &x = list[i];
  return x == "off" ? 0 : uint16_t((0x200 | (x[0] - '0') | (x[1] - '0') << 3 | (x[2] - '0') << 6) << 4);
}

Chip::Reply Chip::cmd(int op, uint32_t total, uint32_t hint, const std::vector<std::pair<uint32_t, uint32_t>> &runs, uint32_t rnd, bool cfg) {
  uint8_t q[140] = {};
  const auto p32 = [&](size_t at, uint32_t v) { std::memcpy(q + at, &v, 4); };
  const auto p16 = [&](size_t at, uint16_t v) { std::memcpy(q + at, &v, 2); };
  const bool st = op == 17;
  n_ = (n_ + 1) & 255;
  // struct sreq of phase8.c; the offsets as struct.pack in e40.py lays them
  p32(0, KEY), p32(4, uint32_t(op)), p32(8, total), p32(12, d_.bus), p32(16, hint), p32(20, n_ | rnd | (cfg ? 1u << 24 | uint32_t(2 | 1 << 3) << 16 : 0)), p32(24, 0), p32(28, FLOOR);
  p32(32, KEY), p32(36, 0), p32(40, 0);
  p16(44, uint16_t(st ? o_.window : 400)), p16(46, uint16_t(ant_ | (st && wide_ ? filter() : 0))), p16(48, 0x40), p16(50, 1), p16(52, 0), p16(54, 0), p16(56, 1);
  if (const std::vector<int> g = gains(); !g.empty()) { p16(56, 2); for (size_t i = 0; i < g.size() && i < 14; i++) q[58 + i] = uint8_t(g[i]); }
  p32(72, 0);
  p16(76, uint16_t(st ? limit_ms_ : 0)), q[78] = uint8_t(st ? o_.threshold : 3), q[79] = uint8_t(st ? o_.batch << 1 | int(o_.overlap) : 4), p32(80, 0);
  q[84] = 1, q[85] = 0, q[86] = 4, q[87] = uint8_t(o_.limit), p32(88, uint32_t(runs.size()));
  if (runs.size() > 5) throw std::logic_error("more than 5 runs");
  for (size_t i = 0; i < runs.size(); i++) p32(92 + 8 * i, runs[i].first), p32(96 + 8 * i, runs[i].second);
  std::vector<uint8_t> r;
  try { r = d_.io(0x719, q, sizeof q, 256); }
  catch (const Refused &e) { throw Stuck(std::string("the driver says: ") + e.what()); }
  Reply a{};
  if (r.size() < sizeof a.x) throw Stuck("a reply of " + std::to_string(r.size()) + " bytes");
  std::memcpy(a.x, r.data(), sizeof a.x), std::memcpy(a.tail, r.data() + sizeof a.x, std::min(sizeof a.tail, r.size() - sizeof a.x));
  if (a.x[0] != KEY) throw Stuck("no answer of ours");
  if (!a.x[1]) {
    tsf_ = a.x[26];
    if (a.x[2] >= 2 && !a.x[3]) throw Stuck("frames left behind: stage " + std::to_string(a.x[2]) + ", left " + std::to_string(a.x[23]));
  }
  return a;
}

bool Chip::quiet(bool on) {
  for (int i = 0; i < 40; i++) {
    uint8_t q[140] = {};
    const uint32_t h[2] = {KEY, on ? 13u : 12u};
    std::memcpy(q, h, 8);
    std::vector<uint8_t> r;
    try { r = d_.io(0x719, q, sizeof q, 256); }
    catch (const Refused &e) { throw Stuck(std::string("the driver says: ") + e.what()); }
    uint32_t s = 1;
    if (r.size() >= 8) std::memcpy(&s, &r[4], 4);
    if (!s) return true;
    nap(.005);
  }
  return false;
}

void Chip::tune() {
  uint8_t q[8] = {};
  const uint16_t mhz = uint16_t(o_.mhz);
  std::memcpy(q, &KEY, 4), std::memcpy(q + 4, &mhz, 2);
  std::vector<uint8_t> r;
  try { r = d_.io(0x718, q, 8, 36); }
  catch (const Refused &e) { throw Stuck(std::string("the driver says: ") + e.what()); }
  uint32_t s = 1;
  if (r.size() >= 8) std::memcpy(&s, &r[4], 4);
  if (s) throw std::runtime_error("tuning refused, status " + std::to_string(s));
  if (!quiet(true)) throw std::runtime_error("quiet refused");   // tuning ends the quiet, so after it
}

double Chip::start() {
  open();
  try { tune(); return calibrate(); }
  catch (const Stuck &) { throw; }
  catch (...) { finish(); throw; }
}

// The ladder: from the most gain the firmware was seen to begin with, the stages behind the first amplifier give way first,
// as that costs the least noise. Not from what the firmware says it has (0x716): that is 5,6,5,1,6 one time and 5,6,2,2,6 the next.
// Level at 5658, antenna 1, in one room with the transmitter, 2027-01-02: 3 steps 1766, 5: 953, 7: 548, 8: 280, 10: 152, 12: 68, 14: 34, 16: 14.
std::vector<int> Chip::gains() const {
  if (cut_ < 0) return o_.gains;
  int g[7] = {5, 6, 5, 1, 6, 0, 0};
  for (int k = std::min(cut_.load(), MAX_CUT); k > 0; k--) { if (g[4] > 1) g[4]--; else if (g[2] > 0) g[2]--; else if (g[1] > 0) g[1]--; else g[0]--; }
  std::vector<int> o(g, g + 7);
  o.insert(o.end(), g, g + 7);
  return o;
}

void Chip::use(int ant, int cut) {
  if (ant == ant_ && cut == cut_) return;
  ant_ = ant, cut_ = cut, next_ = true;
}

void Chip::tune(int mhz) { o_.mhz = mhz, o_.limit = limit0_, rate_ = 0, v_ = -1; tune(); }

double Chip::calibrate() {
  for (int i = 0; i < 12; i++) {
    if (!one(8192, nullptr, nullptr)) continue;            // 10 ms
    // The same setting gives up to 3 % more at the top of the band, and above 25.4 MS/s the frames fall behind
    const int want = std::clamp(int(std::ceil(o_.limit * rate_ / 25.0e6 - 1e-9)), 70, 90);
    if (rate_ <= 25.0e6 && want >= o_.limit - 1) return rate_;
    o_.limit = want, rate_ = 0;
  }
  throw std::runtime_error("no recording in 12 tries");
}

void Chip::home() {
  uint8_t q[8] = {};
  std::memcpy(q, &KEY, 4);
  finish();
  try { d_.io(0x718, q, 8, 36); }
  catch (const Refused &e) { throw Stuck(std::string("the driver says: ") + e.what()); }
}

bool Chip::listen(double ms, std::vector<int16_t> &re, std::vector<int16_t> &im, std::vector<std::pair<size_t, size_t>> &pieces) {
  Ring r(1 << 15);
  const double rate = rate_ > 0 ? rate_ : 24.8e6;
  const uint32_t total = std::clamp((uint32_t(ms * 1e-3 * rate / FRAME_SAMPLES) + 3 + 127) & ~127u, 512u, (1u << 15) - 2048);
  const uint64_t was = out_frames_;
  out_frames_ = 0, clock_.forget();
  const bool ok = one(total, &r, nullptr);
  out_frames_ = was, clock_.forget();
  const size_t n = size_t(r.written.load());
  re.clear(), im.clear(), pieces.clear();
  if (!ok || n < 256) return false;
  re.resize(n * FRAME_SAMPLES), im.resize(re.size());
  Unpacker u(rate);
  u.run(r.mem.data(), n, re.data(), im.data());
  for (auto *v : {&re, &im}) centre(v->data(), v->size(), mean(v->data(), v->size()));
  size_t from = 0;
  for (Gap g; r.take_gap(re.size(), g); from = size_t(g.at) + 3) if (g.at > from + 1000 + 16) pieces.push_back({from, size_t(g.at) - 16 - from});
  if (re.size() > from + 1000) pieces.push_back({from, re.size() - from});
  return true;
}

void Chip::open() {
  const uint8_t z[8] = {};
  bool ok = false;
  try {
    const auto r = d_.io(0x710, z, 4, 4);
    ok = r.size() >= 4 && !std::memcmp(r.data(), "FPV3", 4);
  } catch (const Refused &e) {          // stock firmware answers with an error of its own; 5 is the driver's timeout
    if (e.code == EIO) throw Stuck(e.what());
  }
  if (!ok) throw std::runtime_error("the FPV firmware is not loaded, or not root");
  // Has it the wider filter? A request without the key: refused with an answer and without touching the radio. Older images know another command
  // by this number, whose answer does not fit, and say so with an error
  try { const auto r = d_.io(0x715, z, 4, 44); uint32_t h[2] = {}; if (r.size() >= 44) std::memcpy(h, r.data(), 8); wide_ = h[0] == KEY && h[1] == 2; }
  catch (const Refused &e) { if (e.code == EIO) throw Stuck(e.what()); wide_ = false; }
  if (!wide_) say("this firmware has no wider filter: the picture is worse. Load the newer image");
  const uint8_t mpc[8] = {'m', 'p', 'c', 0, 0, 0, 0, 0};
  try { d_.io(2, z, 4, 4), d_.io(263, mpc, 8, 8), d_.io(86, z, 4, 4); }
  catch (const Refused &e) { throw Stuck(std::string("the driver says: ") + e.what()); }
  nap(o_.settle);                       // its once-a-second round ends the power-up
}

void Chip::finish() {
  if (!quiet(false)) say("the chip did not end its quiet: it hears no packets until the next tuning or op 12");
}

std::vector<int> Chip::round() {        // as e40.py: the buffers of one round, or nothing if they are not certain
  std::vector<int> o;
  int at = -1, lap = 0;
  for (int i = 0; i < 60 && !lap; i++) {
    const Reply r = cmd(11, 128, 1, {}, 0x200, false);
    uint16_t b[64];
    std::memcpy(b, r.tail, sizeof b);
    const int word = int(r.x[7]);
    if (r.x[1]) throw std::runtime_error("mapping refused, status " + std::to_string(r.x[1]));
    if (r.x[2] < 2 || !word) { o.clear(), at = -1; continue; }
    at = at < 0 ? word % 128 : at + 60 * 125 + 42;
    if (at % 128 != word % 128) o.clear(), at = word % 128;
    for (int k = 0; k < 60; k++) {
      const size_t p = size_t(at / 128 + k);
      if (o.size() <= p) o.resize(p + 1);
      if (!b[k]) continue;
      if (o[p] && o[p] != b[k]) { o.clear(), at = -1; break; }
      o[p] = b[k];
    }
    if (at < 0) continue;
    for (size_t p = 300; p + 48 < o.size() && !lap; p++) {
      bool same = true;
      for (size_t k = 4; k < 44 && same; k++) same = !o[k] || !o[p + k] || o[k] == o[p + k];
      if (same) lap = int(p);
    }
    if (lap && int(o.size()) < 2 * lap - 60) lap = 0;
  }
  if (!lap) throw std::runtime_error("no order in the packet memory");
  std::vector<int> buf(static_cast<size_t>(lap));
  for (size_t i = 0; i < o.size(); i++) if (o[i]) buf[i % size_t(lap)] = o[i];
  // One never seen is filled in only where its neighbours leave no doubt, so never behind a jump: the recorder writes there.
  for (int i = 0; i < lap; i++) {
    if (buf[size_t(i)]) continue;
    int a = 1, b = 1;
    while (a < lap && !buf[size_t((i - a + lap) % lap)]) a++;
    while (b < lap && !buf[size_t((i + b) % lap)]) b++;
    const int before = buf[size_t((i - a + lap) % lap)];
    if (!before || buf[size_t((i + b) % lap)] - before != a + b) return {};
    buf[size_t(i)] = before + a;
  }
  std::vector<int> s = buf;
  std::sort(s.begin(), s.end());
  if (s.front() < 104 || s.back() > 735 || std::adjacent_find(s.begin(), s.end()) != s.end()) return {};
  at_ = at;
  return buf;
}

void Chip::learn() {
  buf_.clear();
  for (int i = 0; i < 5 && buf_.empty(); i++) buf_ = round();
  if (buf_.empty()) throw std::runtime_error("the order of the packet buffers does not add up");
  lap_ = int(buf_.size()), runs_.clear();
  int s = 0;
  while (s < lap_ && buf_[size_t(s)] == buf_[size_t((s + lap_ - 1) % lap_)] + 1) s++;
  for (int i = 0; i < lap_; i++) {
    const int q = buf_[size_t((s + i) % lap_)];
    if (!runs_.empty() && runs_.back().second + 1 == q) runs_.back().second = q;
    else runs_.push_back({q, q});
  }
  v_ = (at_ + MAP_FRAMES) % (lap_ * 128);
  std::string t = "packet buffers: round of " + std::to_string(lap_) + ", runs";
  for (const auto &r : runs_) t += " " + std::to_string(r.first) + "-" + std::to_string(r.second);
  say(t);
  if (runs_.size() > 5) throw std::runtime_error(std::to_string(runs_.size()) + " runs, the firmware takes 5: NetworkManager was on the chip? Load the firmware again with it kept off");
}

uint32_t Chip::place(std::vector<std::pair<uint32_t, uint32_t>> &out) {
  for (;;) {
    if (v_ < 0) learn();
    const uint32_t w = W(buf_[size_t(v_ / 128)]) + uint32_t(v_ % 128);
    size_t k = 0;
    while (!(W(runs_[k].first) <= w && w < W(runs_[k].second + 1))) k++;   // (every buffer is in a run)
    if (W(runs_[k].second + 1) - w >= 2100) {
      out.clear();
      for (size_t i = 0; i < runs_.size(); i++) { const auto &r = runs_[(k + i) % runs_.size()]; out.push_back({W(r.first), uint32_t(r.second - r.first + 1) * 128}); }
      return w;
    }
    const Reply r = cmd(11, 128, 1, {}, 0, false);
    if (r.x[1]) throw std::runtime_error("pass refused, status " + std::to_string(r.x[1]));
    v_ = r.x[2] >= 2 ? (v_ + MAP_FRAMES) % (lap_ * 128) : -1;
  }
}

// Copies the frames out behind the writer. Two witnesses: the firmware's count of frames gone out, and the marks.
class Chip::Follower {
 public:
  Follower(Chip &c, uint32_t total, Ring *out, const std::atomic<bool> *stop) : c_(c), d_(c.d_), total_(total), last_(c.tsf_), out_(out), stop_(stop), air0_(c.air_) {
    for (uint64_t f = 8; f < NB; f += 64) mark(f);
    th_ = std::thread([this] { run(); });
  }
  ~Follower() { drop(); }
  void drop() { if (th_.joinable()) done_ = true, th_.join(); }   // no stream came of it
  // After the command: what is left; the memory keeps still now. samples: how many were recorded
  void finish(uint32_t frames, uint32_t samples) {
    drop();
    if (err_) std::rethrow_exception(err_);
    frozen_ = true, gone_ = frames, now_ = samples;
    take_starts(), c_.st_.filled += list_.filled();
    const uint64_t last = std::min<uint64_t>(frames - 1, 2 + samples / FRAME_SAMPLES);   // the last frame is a short one; behind `samples` nothing was recorded
    if (last > pos_ && last - pos_ > NB - 256) overrun(last);
    while (pos_ < last) if (!copy(std::min(last, pos_ + CHUNK))) throw Stuck("the stream is over and frames still change");
  }
 private:
  uint32_t r(uint32_t addr) const {
    const uint32_t v = d_.ram[(addr - Dev::PAGE) >> 2];
    return v;
  }
  volatile uint32_t &word(uint64_t f) const { return reinterpret_cast<volatile uint32_t *>(d_.mem)[32 * (f % NB) + MARK_WORD]; }
  void mark(uint64_t f) const { word(f) = MARK; }
  static uint64_t mark_at(uint64_t f) { return (f + 55) / 64 * 64 + 8; }   // the first mark at or after frame f (f >= 2)
  uint64_t gone() const {
    if (frozen_) return gone_;
    const uint32_t v = r(LIVE + 4);
    if (v == ~0u) throw Stuck("the chip reads as all ones");
    return v;
  }

  void take_starts() {
    const uint32_t n = r(REPLY + 84);
    if (n == ~0u) throw Stuck("the chip reads as all ones");
    if (n > nstart_ + 15) c_.st_.missed += n - 15 - nstart_, nstart_ = n - 15;
    uint32_t e[16][3];
    const uint32_t from = nstart_;
    for (uint32_t k = from; k < n; k++) for (uint32_t i = 0; i < 3; i++) e[k & 15][i] = r(STARTS + 12 * (k & 15) + 4 * i);
    const uint32_t now = r(REPLY + 84);          // entries written over meanwhile do not count
    for (uint32_t k = from; k < n; k++)
      if (now - k > 15) c_.st_.missed++;
      else {
        const uint32_t *v = e[k & 15];           // (the first start has nothing it stopped at)
        list_.add({k, v[0], k ? v[1] : v[0], v[2]}, c_.rate_, fresh_), c_.st_.starts++;
      }
    nstart_ = n;
    starts_.insert(starts_.end(), fresh_.begin(), fresh_.end()), fresh_.clear();
  }
  // The gaps before frame `to` of this stream, to the ring: before the frames themselves
  void tell(uint64_t to, bool skipped = false) {
    for (; !starts_.empty() && starts_.front().first < FRAME_SAMPLES * (to - 2); starts_.pop_front()) {
      const Start &s = starts_.front();
      const bool first = !c_.clock_.any();
      Gap g = c_.clock_.next(air0_ + s.first, air0_ + s.stopped, s.us, c_.rate_);
      if (first || !out_) continue;
      // on the ring's count of samples; what lies in frames we skipped is missing where we go on
      const uint64_t n = s.first, p = FRAME_SAMPLES * (pos_ - 2);
      g.at = FRAME_SAMPLES * c_.out_frames_ + (n > p && !skipped ? n - p : 0);
      if (!out_->gap(g)) c_.st_.gaps_lost++;
    }
  }
  // Frames pos_ .. to - 1, at most CHUNK. False: the writer came round
  bool copy(uint64_t to) {
    const double t = now();
    for (uint64_t a = pos_; out_ && a < to;) {
      const uint64_t s = a % NB, q = (c_.out_frames_ + a - pos_) % out_->frames, n = std::min({to - a, NB - s, out_->frames - q});
      uint8_t *const to_ = &out_->mem[size_t(q) * FRAME_BYTES];
      const size_t at = s * FRAME_BYTES, bytes = size_t(n) * FRAME_BYTES;
      bool good = d_.cached && slow_ < 8;
      if (good) {
        Dev::refresh(d_.cached + at, bytes), std::memcpy(to_, d_.cached + at, bytes);
        // its last frame against the memory itself: should the cache ever give something old, it is seen, and eight times is enough
        good = !std::memcmp(to_ + bytes - FRAME_BYTES, d_.mem + at + bytes - FRAME_BYTES, FRAME_BYTES);
        if (!good) c_.st_.stale++, slow_++;
      }
      if (!good) std::memcpy(to_, d_.mem + at, bytes);
      a += n;
    }
    seen();
    const uint64_t g = gone();
    c_.st_.copy_s = c_.st_.copy_s + now() - t;
    c_.st_.behind = std::max(c_.st_.behind.load(), uint32_t(std::min<uint64_t>(g - std::min(g, pos_), NB)));
    if (g > pos_ && g - pos_ > NB - 256) return false;
    if (!frozen_) for (uint64_t f = mark_at(pos_); f < to; f += 64) mark(f);     // for the next time round
    tell(to);
    c_.air_ = air0_ + FRAME_SAMPLES * (to - 2);
    if (out_) c_.out_frames_ += to - pos_, out_->written.store(c_.out_frames_, std::memory_order_release);
    pos_ = to;
    return true;
  }
  void overrun(uint64_t g) {             // too late: go on in the middle of what is there
    const uint64_t to = g - NB / 2, n = to - pos_;
    c_.st_.overruns++, c_.st_.frames_lost += n;
    take_starts(), tell(to, true);
    if (out_ && !out_->gap({FRAME_SAMPLES * c_.out_frames_, double(FRAME_SAMPLES * n), 0, .01f})) c_.st_.gaps_lost++;
    pos_ = to;
    if (frozen_) return;
    // The marks between writer and reader are gone: set where the writer surely is not yet; before that only the count tells
    unmarked_ = g + 4096;
    for (uint64_t f = mark_at(unmarked_); f < to + NB; f += 64) mark(f);
  }
  uint64_t arrived(uint64_t g) const {   // the frame up to which (exclusive) everything is in the memory
    const uint64_t top = std::min<uint64_t>(g < 2 ? 0 : g - 2, total_ - 1);   // the last one counted may still be on its way
    uint64_t ok = pos_;
    for (uint64_t f = mark_at(pos_); f <= top; ok = f, f += 64)
      if (f >= unmarked_ && word(f) == MARK) break;
    return ok;
  }
  void run() {
    sched_param sp{};
    sp.sched_priority = 4;
    c_.st_.realtime = !pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    try {
      for (;;) {                         // a new command: another timer value, stage 4
        if (done_) return;
        const uint32_t t = r(REPLY + 104);
        if (t && t != last_ && t != ~0u && r(REPLY + 8) == 4) break;
        nap(.0002);
      }
      if (c_.ended_at_ > 0 && out_) c_.st_.pause_ms = std::max(c_.st_.pause_ms.load(), (now() - c_.ended_at_) * 1e3);
      bool halted = false;
      for (double tb = now(), nod = tb; !done_;) {
        if (c_.o_.sleep_every > 0 && now() - nod > c_.o_.sleep_every * 1e-3) nap(c_.o_.sleep_ms * 1e-3), nod = now();
        const double t = now();
        c_.st_.longest_ms = std::max(c_.st_.longest_ms.load(), (t - tb) * 1e3), tb = t;
        if (((stop_ && *stop_) || (out_ && c_.next_)) && !halted) d_.ram[(LIVE + 8 - Dev::PAGE) >> 2] = 1, halted = true;
        const uint64_t g = gone();
        // If the chip does not take the rate the firmware gives up after 40 us, some 256 frames: those go to nobody
        if (g < 512) { nap(.0002); continue; }
        if (g > pos_ && g - pos_ > NB - 256) { overrun(g); continue; }
        uint64_t to = arrived(g);
        seen();
        // What was made after the recorder had ended is not worth giving on, and its count says where that is
        to = std::min<uint64_t>(to, 2 + r(LIVE) / FRAME_SAMPLES);
        if (to <= pos_) { nap(POLL); continue; }
        take_starts();                   // after the frames were seen: whatever lies in them is noted by now
        while (pos_ < to) if (!copy(std::min(to, pos_ + CHUNK))) { overrun(gone()); break; }
      }
    } catch (...) { err_ = std::current_exception(); }
  }

  Chip &c_;
  Dev &d_;
  const uint32_t total_, last_;
  Ring *const out_;
  const std::atomic<bool> *const stop_;
  const uint64_t air0_;
  uint64_t pos_ = 2, unmarked_ = 0, gone_ = 0;
  uint32_t nstart_ = 0, now_ = 0;
  std::deque<Start> starts_;             // not told yet
  StartList list_;
  std::vector<Start> fresh_;
  std::atomic<bool> done_{false};
  bool frozen_ = false;
  int slow_ = 0;                         // pieces that came old out of the cache
  std::exception_ptr err_;
  std::thread th_;
};

// One recording. False: none came of it, but the chip is well: ask again.
bool Chip::one(uint32_t total, Ring *out, const std::atomic<bool> *stop) {
  std::vector<std::pair<uint32_t, uint32_t>> runs;
  const uint32_t w = place(runs);
  const double guess = rate_ > 0 ? rate_ : 40e6 * 1.47 * 32 / o_.limit, need = total * 30 / guess * 1e3;
  limit_ms_ = uint32_t(std::clamp(need * 1.03 + 60, 1.0, 1800.0));   // the driver gives up at 2000
  next_ = false;
  Follower f(*this, total, out, stop);
  const Reply r = cmd(17, total, w, runs, 0, true);
  const uint32_t *x = r.x;
  uint32_t ev[32];
  std::memcpy(ev, r.tail, sizeof ev);
  const uint32_t frames = ev[31] ? ev[31] : total;
  if (x[1]) throw std::runtime_error("refused, status " + std::to_string(x[1]) + (x[1] == 2 ? ": this image has no op 17?" : ""));
  const auto again = [&](const std::string &why) { f.drop(), v_ = -1, st_.retries++, say(why); return false; };
  if (x[2] < 2) return again("something was under way, not started");
  if (!(x[25] >> 16)) { again("the chip started its radio again: tuning anew"); tune(); return false; }
  if (x[7] != w) return again("the frames lay elsewhere: learning the order anew");
  if (!x[21]) throw std::runtime_error("nothing was recorded: the firmware refused the request, status " + std::to_string(x[24]));
  const int64_t next = (v_ + int64_t(30) * (frames - 3) + 7 + 35) % (lap_ * 128);
  if (ev[31] && !ev[30]) { f.drop(), v_ = next, st_.retries++, say("the chip did not take the rate, given up after " + std::to_string(frames) + " frames"); return false; }
  f.finish(frames, x[6] - (ev[31] ? std::min(3u, x[6]) : 0));
  const double ratio = double(x[20] >> 16) / 16384;
  if (ratio > 0) rate_ = 40e6 * ratio * 32 / o_.limit * (1 + o_.ppm * 1e-6);
  ended_at_ = now();
  v_ = next;
  st_.streams++, st_.stalls += x[10], st_.least_lead = std::min(st_.least_lead.load(), int(x[11]));
  return true;
}

void Chip::run(Ring &out, const std::atomic<bool> &stop) {
  struct End { Ring &r; ~End() { r.end = true; } } end{out};
  out_frames_ = 0;                       // a new ring counts from nothing
  clock_.forget();                       // (the recording that told the rate went to nobody)
  const double ms = std::clamp(o_.ms, 5.0, 1700.0);
  const uint32_t total = std::max(128u, (uint32_t(ms * 1e-3 * rate_ / FRAME_SAMPLES) + 3 + 127) & ~127u);
  try {
    for (int tries = 0; !stop;) {
      if (one(total, &out, &stop)) tries = 0;
      else if (++tries > 8) throw std::runtime_error("no recording in 8 tries");
    }
  } catch (const Stuck &) { throw; }
  catch (...) { finish(); throw; }
  finish();
}

}  // namespace rx
