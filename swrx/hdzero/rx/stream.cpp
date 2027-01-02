#include "stream.h"

#include <cstdio>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>

#include "hdz_restore.h"
#include "rate.h"

#if defined(__aarch64__) && !defined(RX_PLAIN)   // RX_PLAIN: as on a PC, to compare the two
#include <arm_neon.h>
#define RX_NEON
#endif

namespace rx {

static_assert(HDZ_L == 14);

Unpacker::Unpacker(double rate) {
  static const std::pair<double, const int16_t *> T[] = {{23.57e6, hdz_taps_2357}, {24.17e6, hdz_taps_2417}, {24.80e6, hdz_taps_2480}, {25.47e6, hdz_taps_2547}};
  const auto *t = T;
  for (const auto &k : T) if (std::abs(k.first - rate) < std::abs(t->first - rate)) t = &k;
  std::copy_n(t->second, HDZ_L, taps_);
}

// One equation a frame: word 15 from its neighbours. And the proof: would the choice have been right?
void Unpacker::learn(const int16_t *w) {
  const int q = w[15];
  double x[HDZ_L];
  int32_t s = 0;
  for (int k = 0; k < HDZ_L; k++) {
    const int v = w[16 + k] + w[14 - k] - 2 * int(HDZ_DC);
    x[k] = v, s += taps_[k] * v;
  }
  const int e = ((s + (1 << 13)) >> 14) + int(HDZ_DC), lo = (q & 255) - (q < 0 ? 2048 : 0);
  bad_ += lo + 256 * std::clamp((e - lo + 128) >> 8, 0, 7) != q, seen_++, sq_ += double((q - int(HDZ_DC)) * (q - int(HDZ_DC)));
  if (seen_ == 1024) level_ = std::sqrt(sq_ / seen_), wrong_ = double(bad_) / seen_, seen_ = bad_ = 0, sq_ = 0;
  if (!fit) return;
  for (int i = 0; i < HDZ_L; i++) {
    for (int k = 0; k <= i; k++) a_[i][k] += x[i] * x[k];
    b_[i] += x[i] * (q - int(HDZ_DC));
  }
  if (++eq_ == 4096) solve();
}

void Unpacker::solve() {  // Cholesky; a little added to the diagonal, or a strong, far oversampled signal leaves it singular
  double l[HDZ_L][HDZ_L] = {}, y[HDZ_L], t = 0;
  for (int i = 0; i < HDZ_L; i++) t += a_[i][i] / int(HDZ_L);
  bool ok = t > 0;
  for (int i = 0; i < HDZ_L && ok; i++)
    for (int k = 0; k <= i; k++) {
      double v = a_[i][k] + (i == k ? 1e-5 * t : 0);
      for (int j = 0; j < k; j++) v -= l[i][j] * l[k][j];
      if (i == k) { ok = v > 0; l[i][i] = std::sqrt(std::max(v, 1e-30)); }
      else l[i][k] = v / l[k][k];
    }
  for (int i = 0; i < HDZ_L; i++) { y[i] = b_[i]; for (int j = 0; j < i; j++) y[i] -= l[i][j] * y[j]; y[i] /= ok ? l[i][i] : 1; }
  for (int i = HDZ_L - 1; i >= 0; i--) { for (int j = i + 1; j < HDZ_L; j++) y[i] -= l[j][i] * y[j]; y[i] /= ok ? l[i][i] : 1; }
  for (double v : y) ok = ok && std::abs(v) < 1.99;  // (false for a NaN only without -ffast-math: l is kept above 0)
  if (ok) { for (int i = 0; i < HDZ_L; i++) taps_[i] = int16_t(std::lround(y[i] * 16384)); fits_++; }
  std::memset(a_, 0, sizeof a_), std::memset(b_, 0, sizeof b_), eq_ = 0;
}

// The first word's Q (hdz_restore.h says how; the same sums): its low byte and its sign are right, near: the 14 words before and after it
static inline int16_t restored(int q, int32_t s) {
  const int e = ((s + (1 << 13)) >> 14) + int(HDZ_DC), lo = (q & 255) - (q < 0 ? 2048 : 0), n = (e - lo + 128) >> 8;
  return int16_t(lo + 256 * std::clamp(n, 0, 7));
}

size_t Unpacker::run(const uint8_t *frames, size_t n_frames, int16_t *re, int16_t *im) {
  constexpr int M = FRAME_SAMPLES;
  static_assert(M == 30 && BACK == 16);
  size_t dirt = 0;
  const int16_t *before = prev_.data();          // the BACK words of Q before this frame
#ifdef RX_NEON
  int16x8_t b0 = vld1q_s16(before), b1 = vld1q_s16(before + 8);
#endif
  for (size_t f = 0; f < n_frames; f++, frames += FRAME_BYTES, re += M, im += M) {
    const auto *const w = reinterpret_cast<const int16_t *>(frames);
    // bits 12-15 must all be the sign, bit 11. Of the first word's Q bits 8-11 are 0
    const int q0 = w[1];
    const bool first = (q0 & 0x0F00) == 0 && ((q0 >> 12 & 15) == 0 || (q0 >> 12 & 15) == 15);
    bool whole = true;
    int32_t s = 0;
#ifdef RX_NEON
    int16x8x2_t a = vld2q_s16(w), b = vld2q_s16(w + 16), c = vld2q_s16(w + 32), d = vld2q_s16(w + 44);   // words 0, 8, 16 and, once more in part, 22 on
    a.val[1] = vsetq_lane_s16(first ? 0 : 0x7FFF, a.val[1], 0);
    const int16x8_t half = vdupq_n_s16(2048);
    const auto up = [&](const int16x8x2_t &v) { return vorrq_u16(vreinterpretq_u16_s16(vaddq_s16(v.val[0], half)), vreinterpretq_u16_s16(vaddq_s16(v.val[1], half))); };
    vst1q_s16(re, a.val[0]), vst1q_s16(re + 8, b.val[0]), vst1q_s16(re + 16, c.val[0]), vst1q_s16(re + 22, d.val[0]);
    vst1q_s16(im, a.val[1]), vst1q_s16(im + 8, b.val[1]), vst1q_s16(im + 16, c.val[1]), vst1q_s16(im + 22, d.val[1]);
    const bool off = vmaxvq_u16(vorrq_u16(vorrq_u16(up(a), up(b)), vorrq_u16(up(c), up(d)))) >> 12;
#else
    unsigned over = 0;
    for (int i = 0; i < M; i++) re[i] = w[2 * i], im[i] = w[2 * i + 1];
    im[0] = first ? 0 : 0x7FFF;
    for (int i = 0; i < M; i++) over |= uint16_t(re[i] + 2048) | uint16_t(im[i] + 2048);
    const bool off = over >> 12;
#endif
    if (off)
      for (int i = 0; i < M; i++)
        if ((uint16_t(re[i] + 2048) | uint16_t(im[i] + 2048)) >> 12) re[i] = im[i] = 0, dirt++, whole = false;
#ifdef RX_NEON
    if (off) a.val[1] = vld1q_s16(im), b.val[1] = vld1q_s16(im + 8), c.val[1] = vld1q_s16(im + 16), d.val[1] = vld1q_s16(im + 22);
    if (first) {   // words 1 .. 16 after it, and those before it from the last one back
      const auto back = [](int16x8_t v) { v = vrev64q_s16(v); return vextq_s16(v, v, 4); };
      const int16x8_t two = vdupq_n_s16(2 * int(HDZ_DC)), t0 = vld1q_s16(taps_), t1 = vld1q_s16(taps_ + 8);
      const int16x8_t x0 = vsubq_s16(vaddq_s16(vextq_s16(a.val[1], b.val[1], 1), back(b1)), two), x1 = vsubq_s16(vaddq_s16(vextq_s16(b.val[1], c.val[1], 1), back(b0)), two);
      int32x4_t m = vmlal_high_s16(vmull_s16(vget_low_s16(x0), vget_low_s16(t0)), x0, t0);
      m = vmlal_high_s16(vmlal_s16(m, vget_low_s16(x1), vget_low_s16(t1)), x1, t1);
      s = vaddvq_s32(m);
    }
    b0 = vextq_s16(b.val[1], c.val[1], 6), b1 = d.val[1];
#else
    if (first) for (int k = 0; k < HDZ_L; k++) s += taps_[k] * (im[1 + k] + before[BACK - 1 - k] - 2 * int(HDZ_DC));
    before = im + M - BACK;
#endif
    if (first) im[0] = restored(q0, s);
    if (whole && (n_++ % 32 == 0 || (fit && !fits_))) learn(im);
  }
  if (n_frames) std::copy(im - BACK, im, prev_.begin());
  return dirt;
}

float mean(const int16_t *x, size_t n) {
  int64_t all = 0;
  for (size_t at = 0; at < n; at += 65536) { int32_t s = 0; for (size_t i = at; i < std::min(n, at + 65536); i++) s += x[i]; all += s; }
  return n ? float(double(all) / double(n)) : 0;
}

void centre(int16_t *x, size_t n, float mean) {
  constexpr int UP = UNIT / 2048;
  const int16_t m = int16_t(std::lround(mean * float(UP)));
  for (size_t i = 0; i < n; i++) x[i] = int16_t(x[i] * UP - m);
}

void StartList::add(const Start &s, double rate, std::vector<Start> &out) {
  const size_t have = last_.size(), m = have ? s.n - last_.back().n - 1 : 0;
  const double told = rate;
  for (size_t R = 1; m && m < 1000 && R <= 5 && R < have; R++) {
    const Start *h[6];
    for (size_t i = 0; i <= R; i++) h[i] = &last_[have - 1 - R + i];
    if (h[R]->n - h[0]->n != R) break;
    std::vector<Start> f;
    Start p = last_.back();
    // the rate by the chip's own clock, if it did not rest in between: the one told is not good enough (Gap)
    double ran = 0;
    for (size_t i = 0; i <= m; i++) ran += double(h[i % R + 1]->stopped - h[i % R]->first);
    rate = ran / (double(int32_t(s.us - p.us)) - double(m + 1) * StartClock::USUAL) * 1e6;
    if (!(std::abs(rate / told - 1) < 2e-3)) rate = told;
    double us = p.us;
    for (size_t i = 0; i <= m; i++) {
      const Start &a = *h[i % R], &b = *h[i % R + 1];
      const uint64_t idle = b.first - b.stopped, len = b.first - a.first;
      p = {p.n + 1, p.first + len, p.first + len - idle, uint32_t(uint64_t(std::llround(us += double(len - idle) / rate * 1e6 + StartClock::USUAL)))};
      if (i < m) f.push_back(p);
    }
    if (p.first != s.first) continue;
    out.insert(out.end(), f.begin(), f.end()), filled_ += m;
    for (const Start &k : f) last_.push_back(k);
    break;
  }
  last_.push_back(s), out.push_back(s);
  while (last_.size() > 8) last_.pop_front();
}

void Gap::at_rate(double rate) {
  if (us < 0) return;
  const double d = us - had / rate * 1e6;      // the recorder rested for d
  const bool usual = std::abs(d - StartClock::USUAL) < StartClock::NEAR;
  lost = (usual ? StartClock::USUAL : std::max(0.0, d)) * rate / 1e6 - idle;
  loose = usual ? 1 : 10;                      // (variances: some samples, and the timer's 25)
}

Gap StartClock::next(uint64_t first, uint64_t stopped, uint32_t us, double rate) {
  Gap g{first, 0, 0};
  if (any_) {
    const uint64_t stop = std::clamp(stopped, std::min(first_, first), first);
    g.idle = double(first - stop), g.us = std::max(0.0, double(int32_t(us - us_))), g.had = double(int64_t(stop - first_));
    g.at_rate(rate);
    g.bad = int(std::min(g.idle, 4096.0)) + 3;   // after a stall a stop is noted up to 3 late
  }
  any_ = true, first_ = first, us_ = us;
  return g;
}

FileSource::FileSource(std::vector<uint8_t> data, std::vector<Gap> gaps, int first) : frames_(data.size() / FRAME_BYTES), gaps_(gaps.begin(), gaps.end()), at_(size_t(first)) {
  auto v = std::make_shared<std::vector<uint8_t>>(std::move(data));
  data_ = std::shared_ptr<const uint8_t>(v, v->data());
}

size_t FileSource::read(uint8_t *dst, size_t max, uint64_t &skipped) {
  skipped = 0;
  while (!holes_.empty() && holes_.front().first <= at_) {
    if (holes_.front().second > at_) skipped += holes_.front().second - at_, at_ = holes_.front().second;
    holes_.pop_front();
  }
  size_t n = std::min(max, frames_ - std::min(frames_, at_));
  if (!holes_.empty()) n = std::min<size_t>(n, holes_.front().first - at_);
  if (n) std::memcpy(dst, data_.get() + at_ * FRAME_BYTES, n * FRAME_BYTES);
  at_ += n;
  return n;
}

bool FileSource::next_gap(uint64_t upto, Gap &g) {
  if (gaps_.empty() || gaps_.front().at >= upto) return false;
  g = gaps_.front(), gaps_.pop_front();
  return true;
}

std::shared_ptr<const uint8_t> map_file(const std::string &p, size_t &size) {
  const int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
  struct stat s;
  if (fd < 0 || fstat(fd, &s)) throw std::runtime_error("cannot read " + p);
  size = size_t(s.st_size);
  void *m = size ? mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
  close(fd);
  if (m == MAP_FAILED) throw std::runtime_error("cannot map " + p);
  return {static_cast<const uint8_t *>(m), [n = size](const uint8_t *q) { munmap(const_cast<uint8_t *>(q), n); }};
}

Recording read_e40(const std::string &path) {  // the four things we need, as json.dump writes them
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot read " + path);
  const std::string t{std::istreambuf_iterator<char>(f), {}};
  const auto value = [&](const char *key) {
    const size_t i = t.find("\"" + std::string(key) + "\":");
    if (i == std::string::npos) throw std::runtime_error(path + " has no \"" + key + "\": not written by e40.py?");
    return i + std::strlen(key) + 3;
  };
  const auto rows = [&](const char *key, size_t width) {  // [[..], [..]] -> the numbers in rows
    std::vector<std::vector<double>> o;
    size_t i = t.find('[', value(key));
    for (int depth = 0; i < t.size(); i++) {
      if (t[i] == '[') { if (++depth == 2) o.emplace_back(); }
      else if (t[i] == ']') { if (--depth == 0) break; }
      else if (depth == 2 && (isdigit(static_cast<unsigned char>(t[i])) || t[i] == '-')) { char *e; o.back().push_back(std::strtod(&t[i], &e)), i = size_t(e - t.data()) - 1; }
    }
    for (const auto &r : o) if (r.size() != width) throw std::runtime_error(path + ": \"" + key + "\" has rows of " + std::to_string(r.size()) + ", not " + std::to_string(width));
    return o;
  };
  Recording r;
  r.rate = std::strtod(&t[value("rate")], nullptr) * 1e6, r.samples = std::strtod(&t[value("samples")], nullptr);
  for (const auto &s : rows("starts", 4)) r.starts.push_back({s[0], s[1], s[2], s[3]});
  for (const auto &s : rows("lost_frames", 2)) r.lost.push_back({uint64_t(s[0]), uint64_t(s[1])});
  return r;
}

std::vector<Gap> Recording::gaps() const {
  std::vector<Gap> o;
  StartClock c;
  StartList list;
  std::vector<Start> all;
  for (const auto &s : starts) list.add({uint32_t(s[0]), uint64_t(s[1]), s[0] > 0 ? uint64_t(s[2]) : uint64_t(s[1]), uint32_t(s[3])}, rate, all);
  for (const Start &s : all) {
    const bool first = !c.any();
    const Gap g = c.next(s.first, s.stopped, s.us, rate);
    if (!first) o.push_back(g);
  }
  return o;
}

bool Ring::gap(Gap g) {
  const size_t i = in_.load(std::memory_order_relaxed);
  if (i - out_.load(std::memory_order_acquire) == GAPS) return false;
  gaps_[i % GAPS] = g;
  in_.store(i + 1, std::memory_order_release);
  return true;
}

bool Ring::take_gap(uint64_t upto, Gap &g) {
  const size_t o = out_.load(std::memory_order_relaxed);
  if (o == in_.load(std::memory_order_acquire) || gaps_[o % GAPS].at >= upto) return false;
  g = gaps_[o % GAPS];
  out_.store(o + 1, std::memory_order_release);
  return true;
}

uint64_t Ring::save(const std::string &path, double rate, uint64_t n) const {
  const uint64_t to = written.load(std::memory_order_acquire), from = to - std::min({to, n, uint64_t(frames) * 3 / 4});
  FILE *f = fopen((path + ".ring").c_str(), "wb"), *t = f ? fopen((path + ".txt").c_str(), "w") : nullptr;
  bool ok = t != nullptr;
  for (uint64_t at = from; ok && at < to;) {
    const size_t k = size_t(std::min<uint64_t>({to - at, 8192, frames - at % frames}));
    ok = fwrite(&mem[size_t(at % frames) * FRAME_BYTES], FRAME_BYTES, k, f) == k, at += k;
  }
  if (t) {
    fprintf(t, "%.3f\n", rate);
    const size_t in = in_.load(std::memory_order_acquire);
    for (size_t i = in - std::min(in, GAPS - 64); i < in; i++)
      if (const Gap g = gaps_[i % GAPS]; g.at > from * FRAME_SAMPLES && g.at < to * FRAME_SAMPLES) fprintf(t, "%llu %.3f %d %g %.0f %.0f %.0f\n", (unsigned long long)(g.at - from * FRAME_SAMPLES), g.lost, g.bad, double(g.loose), g.us, g.had, g.idle);
    ok &= fclose(t) == 0;
  }
  if (f) ok &= fclose(f) == 0;
  return ok ? to - from : 0;
}

RingFile read_ring(const std::string &txt) {
  RingFile r;
  FILE *f = fopen(txt.c_str(), "r");
  if (!f) throw std::runtime_error("cannot read " + txt);
  unsigned long long at;
  double lost, loose, us, had, idle;
  int bad;
  char line[256];
  if (!fgets(line, sizeof line, f) || sscanf(line, "%lf", &r.rate) != 1) r.rate = 0;
  while (fgets(line, sizeof line, f)) {
    const int k = sscanf(line, "%llu %lf %d %lf %lf %lf %lf", &at, &lost, &bad, &loose, &us, &had, &idle);
    if (k < 4) break;
    Gap g{at, lost, bad, float(loose)};
    if (k == 7) g.us = us, g.had = had, g.idle = idle;
    else if (!r.gaps.empty() && r.rate > 0)    // the first such files had four numbers: the others follow from them
      g.idle = std::max(0, bad - 3), g.had = double(at - r.gaps.back().at) - g.idle, g.us = (lost + g.idle + g.had) / r.rate * 1e6;
    r.gaps.push_back(g);
  }
  fclose(f);
  return r;
}

size_t RingSource::read(uint8_t *dst, size_t max, uint64_t &skipped) {
  skipped = 0;
  for (int naps = 0;;) {
    const bool end = r_.end.load(std::memory_order_acquire);
    uint64_t w = r_.written.load(std::memory_order_acquire);
    if (w - at_ > most_) {               // overrun, or later than wanted
      const uint64_t to = w - on_;
      skipped += to - at_, lost_ += to - at_, at_ = to;
    }
    deepest_ = std::max(deepest_, w - at_);
    // a whole read at a time, unless nothing more comes for a while: every small one costs the threads behind a wake-up
    if (w == at_ && end) return 0;
    if (w == at_ || (w - at_ < std::min<uint64_t>(max, guard_) && !end && naps < 8)) {
      std::this_thread::sleep_for(std::chrono::microseconds(250)), naps++;
      continue;
    }
    const size_t pos = size_t(at_ % r_.frames), n = size_t(std::min<uint64_t>({max, w - at_, r_.frames - pos}));
    std::memcpy(dst, r_.mem.data() + pos * FRAME_BYTES, n * FRAME_BYTES);
    std::atomic_thread_fence(std::memory_order_acquire);
    w = r_.written.load(std::memory_order_acquire);
    if (w - at_ > r_.frames - guard_) continue;  // overwritten while it was copied
    at_ += n;
    r_.taken.store(at_, std::memory_order_relaxed);
    return n;
  }
}

}  // namespace rx
