#include "receiver.h"

#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <cstring>
#include <time.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include "../hdz/blocks.h"
#include "../hdz/eight.h"
#include "../hdz/tables.h"

namespace rx {

double thread_cpu() {
  timespec t;
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
  return double(t.tv_sec) + double(t.tv_nsec) * 1e-9;
}

namespace {

template <class B> class Queue {
 public:
  Queue(size_t cap, bool wait) : cap_(cap), wait_(wait) {}
  // false: the oldest was thrown away to make room
  bool push(B b) {
    std::unique_lock<std::mutex> l(m_);
    bool kept = true;
    if (wait_) room_.wait(l, [&] { return q_.size() < cap_; });
    else if (q_.size() >= cap_) { q_.pop_front(), kept = false; if (!q_.empty()) mark(q_.front()); else mark(b); }
    q_.push_back(std::move(b));
    l.unlock(), have_.notify_one();
    return kept;
  }
  bool pop(B &b) {
    std::unique_lock<std::mutex> l(m_);
    have_.wait(l, [&] { return !q_.empty() || end_; });
    if (q_.empty()) return false;
    b = std::move(q_.front()), q_.pop_front();
    l.unlock(), room_.notify_one();
    return true;
  }
  void end() { { std::lock_guard<std::mutex> l(m_); end_ = true; } have_.notify_all(); }
 private:
  static void mark(B &b) { if constexpr (requires { b.after_loss; }) b.after_loss = true; }
  const size_t cap_;
  const bool wait_;
  std::mutex m_;
  std::condition_variable have_, room_;
  std::deque<B> q_;
  bool end_ = false;
};

template <class V> class Pool {
 public:
  V get() { std::lock_guard<std::mutex> l(m_); if (v_.empty()) return V(); V v = std::move(v_.back()); v_.pop_back(); return v; }
  void put(V v) { std::lock_guard<std::mutex> l(m_); if (v_.size() < 64) v_.push_back(std::move(v)); }
 private:
  std::mutex m_;
  std::vector<V> v_;
};

using Block = std::vector<cf>;   // 27 MS/s samples, inside the input stage

// What is known of a block of samples. head, tail: how many at its start and end were not received (filled in, or next to what was)
struct Kind { bool lost = false, cut = false; size_t head = 0, tail = 0; };   // lost: all of it, told to the front end as such. cut: time was left out before it
struct YBlock { hdz::Samples y; Kind kind; bool after_loss = false; };
struct EBlock { std::vector<hdz::EqIn> syms; bool after_loss = false; };
struct CBlock { std::vector<uint8_t> cells; const hdz::Mode *mode = nullptr; int row0 = 0, row1 = 0; bool after_loss = false; std::shared_ptr<const hdz::Osd> osd; };   // cells: from row0's first

// As the front end keeps them: 16-bit floats, I and Q apart, 16 = full scale
void to_samples(const cf *y, size_t n, hdz::Samples &out) {
  using hdz::f4;
  out.resize(n);
  const auto eight = [](const float *p, uint16_t *re, uint16_t *im) {
#ifdef __aarch64__
    const float32x4x2_t a = vld2q_f32(p), b = vld2q_f32(p + 8);
    hdz::store8w(re, hdz::to_halves(f4(a.val[0]) * 16.0f, f4(b.val[0]) * 16.0f)), hdz::store8w(im, hdz::to_halves(f4(a.val[1]) * 16.0f, f4(b.val[1]) * 16.0f));
#else
    const f4 a = hdz::load4(p), b = hdz::load4(p + 4), c = hdz::load4(p + 8), d = hdz::load4(p + 12);
    const auto part = [](f4 x, f4 y, int odd) { return odd ? __builtin_shufflevector(x, y, 1, 3, 5, 7) * 16.0f : __builtin_shufflevector(x, y, 0, 2, 4, 6) * 16.0f; };
    hdz::store8w(re, hdz::to_halves(part(a, b, 0), part(c, d, 0))), hdz::store8w(im, hdz::to_halves(part(a, b, 1), part(c, d, 1)));
#endif
  };
  const float *p = reinterpret_cast<const float *>(y);
  size_t i = 0;
  for (; i + 8 <= n; i += 8) eight(p + 2 * i, &out.re[i], &out.im[i]);
  if (i < n) {
    float last[16] = {};
    uint16_t re[8], im[8];
    std::copy(p + 2 * i, p + 2 * n, last), eight(last, re, im);
    std::copy(re, re + (n - i), &out.re[i]), std::copy(im, im + (n - i), &out.im[i]);
  }
}

constexpr size_t CHUNK = 512;                            // frames read at a time: 15360 samples, 0.6 ms. At 128 handing them from thread
                                                         // to thread took the Switch half a core
constexpr size_t WAITING = 32;                           // blocks between two threads
constexpr size_t HEAD = 16384;                           // room in front of them, for the samples that still wait
constexpr size_t MEASURE = 300000;                       // samples the rate is measured on: 12 ms
constexpr size_t PIECE = 13000;                           // and the shortest stretch between two gaps that helps (13 symbols)
constexpr size_t REST = 4 * MEASURE;                     // without a signal: left out before it is tried again
constexpr size_t HOLD = 48;                              // samples kept back: a gap may follow that makes them invalid
constexpr size_t AFTER_START = 3;                        // the first samples after a start can be old ones too (measured: up to 3)
constexpr double LONG_GAP = double(hdz::kLostMost) / 40e6;   // s, 3.3 ms: above this a gap is not filled, only the symbols' places are kept, and the picture goes
constexpr size_t BEFORE = 12 * hdz::T + hdz::N + 64;     // 27 MS/s samples before a gap its alignment looks at
constexpr size_t SETTLE = 24 * hdz::T;                    // after time was left out; the equalizer adds 16 symbols of its own
constexpr size_t NEAR = 2 * hdz::T + hdz::N;             // samples that tell the place on their own (2 symbols)
constexpr size_t AFTER = 12 * hdz::T + hdz::N + 64;      // and after it

// Samples that wait. New ones are not copied behind them: they are copied in front of the new ones, which are many more.
struct Waiting {
  std::vector<int16_t> v;
  size_t a = 0;
  size_t size() const { return v.size() - a; }
  int16_t *data() { return v.data() + a; }
  int16_t &operator[](size_t i) { return v[a + i]; }
  void drop(size_t n) { a += n; }
  void clear() { a = v.size(); }
  void join(std::vector<int16_t> &fresh) {   // fresh: from HEAD on. Gets an old buffer in return
    const size_t n = size();
    if (n > HEAD) { v.insert(v.end(), fresh.begin() + long(HEAD), fresh.end()); return; }
    if (n) std::memcpy(&fresh[HEAD - n], data(), n * sizeof(int16_t));
    v.swap(fresh), a = HEAD - n;
  }
};

// Everything in front of the front end. Blocks of 27 MS/s samples go to `out`.
class Input {
 public:
  using OutFn = std::function<void(const std::vector<cf> &, const Kind &)>;
  Input(Source &s, const Options &o, Stats &st, OutFn out)
      : src_(s), o_(o), st_(st), out_(std::move(out)), rs_(o.rate, o.filter), un_(o.rate), raw_(CHUNK * FRAME_BYTES), measured_(!o.measure_rate) {
    st_.rate = o.rate, un_.fit = o.fit_first;
  }
  void correct(double ppm) { follow_ = ppm; }   // from the sync side's thread, as the next
  void again() { again_ = true; }               // no picture for long: perhaps another transmitter, measure the rate anew
  // One read, as samples, with the gaps in it. The first half of the work, on a thread of its own if there are threads;
  // it touches nothing of the second half (step).
  struct Raw { std::vector<int16_t> re, im; uint64_t skipped = 0; std::vector<Gap> before, gaps; };
  bool fetch(Raw &r) {
    r.before.clear(), r.gaps.clear(), r.skipped = 0;
    double c = cpu();
    const size_t n = src_.read(raw_.data(), CHUNK, r.skipped), m = n * FRAME_SAMPLES;
    lap(st_.copy, c);
    if (!n) return false;
    if (r.skipped) {
      for (Gap g; src_.next_gap(fetched_ + r.skipped * FRAME_SAMPLES, g);) r.before.push_back(g);
      fetched_ += r.skipped * FRAME_SAMPLES, un_.lost();
    }
    r.re.resize(HEAD + m), r.im.resize(HEAD + m);
    st_.dirt += un_.run(raw_.data(), n, &r.re[HEAD], &r.im[HEAD]);
    st_.level = un_.level(), st_.first_wrong = un_.wrong();
    dc(&r.re[HEAD], &r.im[HEAD], m);
    for (Gap g; src_.next_gap(fetched_ + m, g);) r.gaps.push_back(g);
    fetched_ += m;
    lap(st_.unpack, c);
    return true;
  }
  void finish() { go(true); }
  void step(Raw &r) {                   // (takes the samples out of it)
    if (r.skipped) {  // as a gap of whole frames; the samples' count is the writer's
      st_.skipped_frames += r.skipped;
      for (const Gap &g : r.before) pend_.push_back({re_.size(), std::max(0.0, g.lost), false, g.loose, 0, g});
      pend_.push_back({re_.size(), double(r.skipped) * FRAME_SAMPLES, false, .01f}), count_ += r.skipped * FRAME_SAMPLES;
    }
    const size_t at = re_.size(), m = r.re.size() - HEAD;
    re_.join(r.re), im_.join(r.im);
    for (size_t i = at; i < at + after_; i++) re_[i] = im_[i] = 0;
    after_ = 0;
    for (const Gap &g : r.gaps) {
      // (never before what was held back: gaps are announced before the samples after them)
      const size_t p = size_t(std::max<int64_t>(0, int64_t(at) + int64_t(g.at - count_)));
      const size_t bad = g.bad > 0 ? size_t(g.bad) : size_t(o_.gap_dirty), to = std::min(p + AFTER_START, re_.size());
      for (size_t i = p - std::min(p, bad); i < to; i++) re_[i] = im_[i] = 0;
      after_ = p + AFTER_START - to;
      pend_.push_back({p, g.lost, false, g.loose, std::min(p, bad), g});
    }
    count_ += m, st_.samples += m;
    if (rest_) {  // (no signal)
      const size_t d = std::min(rest_, re_.size());
      rest_ -= d, re_.clear(), im_.clear(), pend_.clear();
      return;
    }
    go(false);
  }

 private:
  struct Pend { size_t at; double lost; bool cut = false; float loose = 1; size_t bad = 0; Gap g{}; };   // bad: samples before it that were no samples. g: as told, until `lost` is by the measured rate
  // (a system call each time, 40 000 a second: only when asked for)
  double cpu() const { return o_.profile ? thread_cpu() : 0; }
  void lap(double &sum, double &c) const { const double t = cpu(); sum += t - c, c = t; }

  // the mean of what came, a running mean of some 16 ms, off what comes: the centre carriers are empty, so it costs nothing
  void dc(int16_t *re, int16_t *im, size_t m) {
    const float a = mean(re, m), b = mean(im, m);
    dcn_ = std::min(dcn_ + 1, 25.f);
    dcr_ += (a - dcr_) / dcn_, dci_ += (b - dci_) / dcn_;
    centre(re, m, dcr_), centre(im, m, dci_);
  }

  void take(size_t n, size_t bad = 0) {  // n waiting samples through the resampler, the last `bad` of them zeros
    const size_t tail = bad ? size_t(double(bad) * OUT_RATE / rs_.rate()) + 1 : 0;
    for (size_t o = 0; o < n;) {
      const size_t m = std::min<size_t>(n - o, 16384);
      Block y = buf();
      if (y.size() < rs_.room(double(m))) y.resize(rs_.room(double(m)));
      y.resize(rs_.process(&re_[o], &im_[o], m, y.data()));
      o += m;
      const size_t k = y.size();
      send(std::move(y), {false, false, std::min(k, head_), o >= n ? std::min(k, tail) : 0}), head_ -= std::min(k, head_);
    }
    re_.drop(n), im_.drop(n);
    for (Pend &p : pend_) p.at -= n;
  }
  Block buf() { if (free_.empty()) return {}; Block b = std::move(free_.back()); free_.pop_back(); return b; }
  void forget() { for (Block &b : recent_) free_.push_back(std::move(b)); recent_.clear(), ntail_ = 0; }
  void send(Block y, Kind k) {
    // If the place was a little off after the cut, the channel's estimate is good for nothing until it is through, and
    // what comes out looks like a header: a picture of noise. So nothing counts for that long.
    if (cut_) deaf_ = SETTLE;
    const size_t n = y.size();
    sent_ += n;
    k.cut = deaf_ > 0;
    if (n) out_(y, k), cut_ = false, deaf_ -= std::min(deaf_, n);
    if (!o_.align) { free_.push_back(std::move(y)); return; }
    ntail_ += n, recent_.push_back(std::move(y));   // the last BEFORE samples, for the next gap
    while (ntail_ - recent_.front().size() >= BEFORE + 64) ntail_ -= recent_.front().size(), free_.push_back(std::move(recent_.front())), recent_.pop_front();
  }

  void go(bool last) {
    double c = cpu();
    if (again_.exchange(false) && o_.measure_rate) measured_ = false, once_ = true, forget(), cut_ = true, st_.measured_again++;
    if (!measured_) {
      if (re_.size() < MEASURE && !last) return;
      std::vector<std::pair<size_t, size_t>> pieces;  // between the gaps
      size_t a = 0;
      for (const Pend &p : pend_) { if (p.at > a + PIECE) pieces.push_back({a, p.at - a}); a = p.at; }
      if (re_.size() > a + PIECE) pieces.push_back({a, re_.size() - a});
      const double r = estimate_rate(re_.data(), im_.data(), pieces, st_.rate);
      lap(st_.measure, c);
      if (r > 0) { if (!once_ || std::abs(r / st_.rate - 1) > 30e-6) rs_.set_rate(r), st_.rate = r; measured_ = true; }   // (what was followed for long is the better one)
      else if (last) return;
      else {  // no signal: look at the next stretch
        re_.clear(), im_.clear(), pend_.clear(), rest_ = REST;
        return;
      }
    }
    if (const double p = follow_.exchange(0); p != 0) {
      const double r = rs_.rate() * (1 + p * 1e-6);
      rs_.set_rate(r), st_.rate = r, st_.rate_steps++;
    }
    for (Pend &p : pend_) {
      if (p.g.us >= 0) p.g.at_rate(rs_.rate()), p.lost = p.g.lost, p.loose = p.g.loose, p.g.us = -1;   // (the chip's own rate is not good enough: Gap)
      if (p.lost > LONG_GAP * rs_.rate()) {  // too long to fill with zeros: whole rounds of the four pilot phases out of it
        const double four = 4 * hdz::T * rs_.rate() / OUT_RATE;
        p.lost -= four * std::floor(p.lost / four - 1), p.cut = true;
      }
    }
    while (!pend_.empty()) {
      if (pend_.front().at) { take(pend_.front().at, pend_.front().bad); lap(st_.resample, c); }
      // gaps too close to one another to see symbols between them are taken as one piece of work
      size_t k = 1;
      const size_t need = size_t(double(AFTER) * rs_.rate() / OUT_RATE) + 200;
      while (k < pend_.size() && pend_[k].at - pend_[k - 1].at < NEAR) k++;
      const size_t from = pend_[k - 1].at;
      double add = 0;
      if (o_.align && ntail_ >= NEAR + 40) {
        if (re_.size() < from + need && !last && k == pend_.size()) return;   // wait for the symbols after it
        const size_t upto = std::min(re_.size(), k < pend_.size() ? pend_[k].at : re_.size());
        add = upto > from + NEAR ? aligned(k, from, std::min(upto - from, need)) : 0;
        lap(st_.align, c);
      }
      float loose = 0;
      for (size_t i = 0; i < k; i++) loose += pend_[i].loose;
      for (size_t i = 0; i < k; i++) {
        if (i) take(pend_.front().at, pend_.front().bad);
        const double told = pend_.front().lost;
        const double used = std::max(0.0, std::max(0.0, told) + o_.gap_add + add * double(pend_.front().loose / loose));
        cut_ |= pend_.front().cut;
        Block y = buf();
        if (y.size() < rs_.room(used + 1)) y.resize(rs_.room(used + 1));
        y.resize(rs_.gap(used, y.data()));
        const size_t k_ = y.size();
        send(std::move(y), {used > o_.mark_us * 1e-6 * rs_.rate(), false, k_, 0});
        head_ = size_t(double(AFTER_START + size_t(o_.filter.taps)) * OUT_RATE / rs_.rate()) + 1;   // (what the filter still reads of it)
        if (st_.gaps.size() < 4096) st_.gaps.push_back({told, used});
        pend_.pop_front();
      }
      forget();  // what came before it says nothing about the next one until there is enough after it
      lap(st_.resample, c);
    }
    take(re_.size() - (last ? 0 : std::min(re_.size(), std::max(HOLD, size_t(o_.gap_dirty)))));  // the last few: a gap may follow
    lap(st_.resample, c);
  }

  // How many input samples the first k gaps are longer than told, together: the symbols' place after them against before
  double aligned(size_t k, size_t from, size_t n) {
    const size_t before = std::min(BEFORE, ntail_ - 40);   // (less when the gap before this one is near)
    // The symbols' place in the count of samples sent goes on through the gaps: that is what this is for. So both are
    // looked for near where the last ones were.
    const auto mod = [](double v) { return v - hdz::T * std::floor(v / hdz::T); };
    const double start = double((sent_ - before) % hdz::T);
    const cf *tail = recent_.back().data() + recent_.back().size() - before;
    if (recent_.back().size() < before) {   // over more than one block: in one piece
      if (tail_.size() < before) tail_.resize(before);
      size_t left = before;
      for (size_t i = recent_.size(); i-- && left;) { const auto &b = recent_[i]; const size_t m = std::min(left, b.size()); left -= m; if (m) std::memcpy(static_cast<void *>(&tail_[left]), b.data() + b.size() - m, m * sizeof(cf)); }
      tail = tail_.data();
    }
    const Timing a = symbol_timing(tail, before, place_ < 0 ? -1 : mod(place_ - start), 12);
    RateResampler t = rs_;  // a try: the same filter state, nothing sent
    std::vector<cf> &y = try_;   // (kept, and never shortened: fresh memory each time costs more than what is done with it)
    size_t o = 0, len = 0;
    const auto room = [&](double m) { if (y.size() < len + t.room(m)) y.resize(len + t.room(m)); return len; };
    for (size_t i = 0; i < k; i++) {
      const size_t m = pend_[i].at - o;
      size_t at = room(double(m));
      len = at + t.process(&re_[o], &im_[o], m, &y[at]), o += m;
      const double g = std::max(0.0, std::max(0.0, pend_[i].lost) + o_.gap_add);
      at = room(g + 1), len = at + t.gap(g, &y[at]);
    }
    const size_t skip = len;
    const size_t at = room(double(n));
    len = at + t.process(&re_[from], &im_[from], n, &y[at]);
    if (len < skip + 40 + size_t(hdz::T + hdz::N)) return 0;
    if (a.quality < 0.5) { place_ = -1; return 0; }
    place_ = mod(start + a.at);
    const Timing b = symbol_timing(&y[skip + 40], len - skip - 40, mod(place_ - double((sent_ + skip + 40) % hdz::T)), int(o_.align_max));
    if (b.quality < 0.5) return 0;
    // places on one count: tail_ ends where y begins
    double d = (double(before) - a.at) + double(skip + 40) + b.at;  // from a symbol's start before to one after
    d -= hdz::T * std::round(d / hdz::T);
    const double in = -d * rs_.rate() / OUT_RATE;  // it starts d late: that much too many samples were put in
    return std::abs(in) <= o_.align_max * double(k) ? in : 0;
  }

  Source &src_;
  const Options &o_;
  Stats &st_;
  OutFn out_;
  std::vector<Block> free_;
  RateResampler rs_;
  Unpacker un_;
  std::vector<uint8_t> raw_;
  Waiting re_, im_;    // unpacked, not resampled yet
  std::deque<Pend> pend_;         // gaps before re_[at]
  std::deque<Block> recent_;      // the last blocks sent since the last gap, BEFORE samples of them or more: ntail_
  size_t ntail_ = 0;
  std::vector<cf> tail_, try_;
  uint64_t fetched_ = 0;          // samples, as count_: the first half's
  uint64_t count_ = 0, sent_ = 0;
  double place_ = -1;             // where symbols start, in samples sent modulo a symbol; negative: not known
  bool cut_ = false;              // the next block comes after time was left out: the picture in progress is lost
  size_t deaf_ = 0;
  size_t head_ = 0;               // 27 MS/s samples that still have to do with the last gap
  size_t after_ = 0, rest_ = 0;   // samples still to be zeroed; to be left out
  float dcr_ = 0, dci_ = 0, dcn_ = 0;
  bool measured_, once_ = false;
  std::atomic<double> follow_{0};
  std::atomic<bool> again_{false};
};

}  // namespace

Stats receive(Source &src, const Options &o, const PictureFn &on_picture, const std::atomic<bool> *stop, const std::function<void(const Stats &)> &every_second) {
  Stats st;
  hdz::FrontEnd fe(0.0);
  fe.set_strips(o.strips), fe.set_doubt(o.hide);
  std::vector<uint8_t> own(o.buffer ? 0 : size_t(hdz::MAX_W) * hdz::MAX_H * 4);
  hdz::HideState hidden;               // the blocks' side
  hdz::HideCount judged;
  uint8_t *rgbx = own.data();          // the picture being made
  const auto place = [&](const hdz::Mode &m, int row0) { if (row0 == 0 && o.buffer) rgbx = o.buffer(m); };
  // rows `from` up to `to` of those a block brought (a multiple of kHideRows from its first), by any thread
  const auto draw = [&](const hdz::Mode &m, const uint8_t *cells, size_t n, int row0, int from, int to, const hdz::Hide &h) {
    const size_t u = size_t(from) * size_t(m.units);
    const hdz::Hide part{h.age + 4 * u, h.shown + size_t(m.unit.cells()) * u, &judged};
    const size_t skip = std::min(n, size_t(from) * m.row_cells());
    hdz::decode_rows(m, cells + skip, n - skip, rgbx + size_t(row0 + from) * 8 * size_t(m.w) * 4, 0, to - from, nullptr, o.hide ? &part : nullptr);
  };
  std::atomic<uint64_t> dropped{0}, pictures{0}, locks{0};
  bool was_locked = false;
  Pool<hdz::Samples> spool;
  Pool<std::vector<hdz::EqIn>> epool;
  Pool<std::vector<uint8_t>> cpool;
  std::mutex sm;  // the front end's status for every_second
  hdz::Status shown{};
  const auto running = [&] { return !stop || !*stop; };

  const auto block = [&](const std::vector<cf> &y, const Kind &k) {
    YBlock b{spool.get(), k, k.cut};
    to_samples(y.data(), y.size(), b.y);
    if (!k.lost)   // nothing at all in a hole: what belongs there is worked out (hdz/holes.h)
      for (auto *v : {&b.y.re, &b.y.im}) std::fill_n(v->begin(), k.head, uint16_t(0)), std::fill_n(v->end() - long(k.tail), k.tail, uint16_t(0));
    return b;
  };

  // the front end's side, and the clock: its reading, once it has settled, goes back into the rate
  Input *input = nullptr;
  uint64_t seen = 0, settle = 0, held = 0, had = 0;
  double ppm = 0;
  int readings = 0;
  const auto sync = [&](YBlock &b, std::vector<hdz::EqIn> &out) {
    const size_t n = b.y.size();
    fe.hole(0, b.kind.head), fe.hole(n - b.kind.tail, n);
    fe.push_sync(b.y, out, nullptr, {0, b.kind.lost ? n : 0});
    seen += b.y.size();
    const hdz::Status s = fe.status();
    { std::lock_guard<std::mutex> l(sm); shown = s; }
    locks += s.locked && !was_locked, was_locked = s.locked;
    // (not by the lock: with a clock 300 ppm off the front end locks and loses it again and again)
    if (s.frames != had) had = s.frames, held = seen;
    else if (seen - held > 27000000 * 6 / 10) held = seen, input->again();
    if (!s.locked) {
      settle = seen, ppm = 0, readings = 0;
      return;
    }
    // the mean over the second half of 0.2 s: every gap gives the front end's loop a kick
    if (o.follow_ppm > 0 && seen - settle > 27000000 / 10) ppm += s.clock_ppm, readings++;
    if (o.follow_ppm > 0 && seen - settle > 27000000 / 5) {
      const double m = ppm / readings;
      settle = seen, ppm = 0, readings = 0;
      if (std::abs(m) > o.follow_ppm && std::abs(m) < 1000) input->correct(m);
    }
  };

  if (!o.threads) {
    std::vector<std::vector<hdz::EqIn>> done;
    double c = 0;
    const auto lap = [&](double &sum) { const double t = thread_cpu(); sum += t - c, c = t; };
    const hdz::FrontEnd::FrameFn cells = [&](const uint8_t *p, size_t n, const hdz::Mode &m, int r0, int r1) {
      lap(st.equalize);
      place(m, r0);
      draw(m, p, n, r0, 0, r1 - r0, hidden.from(m, r0, r1));
      lap(st.blocks);
      if (r1 == m.rows) pictures++;
      if (o.osd && !r0 && r1 == m.rows) o.osd(rgbx, m, fe.osd());
      on_picture(rgbx, m, r0, r1, p, n);
      c = thread_cpu();
    };
    std::vector<YBlock> blocks;
    Input in(src, o, st, [&](const std::vector<cf> &y, const Kind &k) { blocks.push_back(block(y, k)); });
    input = &in;
    Input::Raw raw;
    for (bool more = true; more && running();) {
      more = in.fetch(raw);
      if (more) in.step(raw); else in.finish();
      for (YBlock &b : blocks) {
        std::vector<hdz::EqIn> e = epool.get();
        e.clear();
        c = thread_cpu();
        sync(b, e);
        lap(st.sync);
        if (b.after_loss) fe.equalize_gap();
        fe.equalize(std::move(e), cells, done);
        lap(st.equalize);
        for (auto &v : done) epool.put(std::move(v));
        done.clear();
        spool.put(std::move(b.y));
      }
      blocks.clear();
    }
  } else {
    // Full: the stage before waits, and in the end the ring overruns, which says exactly how much is missing. Blocks
    // thrown away in between would leave the front end to find out by itself. Only whole pictures go (or strips).
    Queue<YBlock> yq(WAITING, true);
    Queue<EBlock> eq(WAITING, true);
    Queue<CBlock> cq(o.strips ? 64 : 4, o.wait);
    std::thread ts([&] { pthread_setname_np(pthread_self(), "hd-sync");
      if (const id_t me = id_t(syscall(SYS_gettid)); o.lift) setpriority(PRIO_PROCESS, me, getpriority(PRIO_PROCESS, me) - o.lift);
      bool loss = false;
      for (YBlock b; yq.pop(b);) {
        EBlock e;
        loss |= b.after_loss;
        e.syms = epool.get(), e.syms.clear();
        sync(b, e.syms);
        spool.put(std::move(b.y));
        if (e.syms.empty()) { epool.put(std::move(e.syms)); continue; }
        e.after_loss = loss, loss = false;
        if (!eq.push(std::move(e))) dropped++;
      }
      eq.end();
      st.th_sync = thread_cpu();
    });
    std::thread te([&] { pthread_setname_np(pthread_self(), "hd-equalize");
      std::vector<std::vector<hdz::EqIn>> done;
      std::shared_ptr<const hdz::Osd> osd;   // the data link's screen belongs to this thread: a copy for the blocks', a new one when it changed
      const hdz::FrontEnd::FrameFn cells = [&](const uint8_t *p, size_t n, const hdz::Mode &m, int r0, int r1) {
        CBlock b;
        b.cells = cpool.get(), b.cells.assign(p, p + n), b.mode = &m, b.row0 = r0, b.row1 = r1;
        if (o.osd && (!osd || osd->serial != fe.osd().serial)) osd = std::make_shared<hdz::Osd>(fe.osd());
        b.osd = osd;
        if (!cq.push(std::move(b))) dropped++;
      };
      for (EBlock b; eq.pop(b);) {
        if (b.after_loss) fe.equalize_gap();
        fe.equalize(std::move(b.syms), cells, done);
        for (auto &v : done) epool.put(std::move(v));
        done.clear();
      }
      cq.end();
      st.th_equalize = thread_cpu();
    });
    // two threads take the rows of a picture, as many at a time as are judged together
    std::mutex hm;
    std::condition_variable hcv;
    const CBlock *job = nullptr;
    hdz::Hide memory{};
    bool helping = false, quit = false;
    std::atomic<int> next{0};
    const auto rows = [&](const CBlock &b) { for (int r, n = b.row1 - b.row0; (r = next.fetch_add(hdz::kHideRows)) < n;) draw(*b.mode, b.cells.data(), b.cells.size(), b.row0, r, std::min(n, r + hdz::kHideRows), memory); };
    std::thread helper([&] { pthread_setname_np(pthread_self(), "hd-blocks2");
      std::unique_lock<std::mutex> l(hm);
      for (;;) {
        hcv.wait(l, [&] { return job || quit; });
        if (!job) break;
        const CBlock *b = job;
        job = nullptr, helping = true;
        l.unlock(), rows(*b), l.lock();
        helping = false, hcv.notify_all();
      }
      st.th_blocks[1] = thread_cpu();
    });
    std::thread tb([&] { pthread_setname_np(pthread_self(), "hd-blocks");
      for (CBlock b; cq.pop(b);) {
        next = 0, memory = hidden.from(*b.mode, b.row0, b.row1);
        place(*b.mode, b.row0);
        const bool big = b.row1 - b.row0 > 10;
        if (big) { { std::lock_guard<std::mutex> l(hm); job = &b; } hcv.notify_all(); }
        rows(b);
        if (big) { std::unique_lock<std::mutex> l(hm); job = nullptr; hcv.wait(l, [&] { return !helping; }); }
        if (b.row1 == b.mode->rows) pictures++;
        if (b.osd && !b.row0 && b.row1 == b.mode->rows) o.osd(rgbx, *b.mode, *b.osd);
        on_picture(rgbx, *b.mode, b.row0, b.row1, b.cells.data(), b.cells.size());
        cpool.put(std::move(b.cells));
      }
      { std::lock_guard<std::mutex> l(hm); quit = true; }
      hcv.notify_all();
      st.th_blocks[0] = thread_cpu();
    });
    const double c0 = thread_cpu();
    pthread_setname_np(pthread_self(), "hd-resample");
    Input in(src, o, st, [&](const std::vector<cf> &y, const Kind &k) { if (!yq.push(block(y, k))) dropped++; });
    input = &in;
    uint64_t told = 0;
    // unpacking on its own thread: with the resampler behind it on one it took 97 % of a core of the Switch
    Queue<Input::Raw> rq(WAITING, true);
    Pool<Input::Raw> rpool;
    std::thread tu([&] { pthread_setname_np(pthread_self(), "hd-unpack");
      const double u0 = thread_cpu();
      for (Input::Raw r = rpool.get(); running() && in.fetch(r); r = rpool.get()) rq.push(std::move(r));
      rq.end();
      st.th_unpack = thread_cpu() - u0;
    });
    for (Input::Raw r; rq.pop(r); rpool.put(std::move(r))) {
      in.step(r);
      if (every_second && st.samples - told > uint64_t(st.rate * o.report_s)) {
        told = st.samples;
        st.pictures = pictures, st.dropped_blocks = dropped, st.judged = judged.blocks, st.bad = judged.bad, st.locks = locks;
        { std::lock_guard<std::mutex> l(sm); st.st = shown; }
        every_second(st);
      }
    }
    in.finish();
    yq.end();
    st.th_input = thread_cpu() - c0;
    tu.join(), ts.join(), te.join(), tb.join(), helper.join();
  }
  st.st = fe.status(), st.pictures = pictures, st.dropped_blocks = dropped, st.judged = judged.blocks, st.bad = judged.bad, st.locks = locks;
  return st;
}

}  // namespace rx
