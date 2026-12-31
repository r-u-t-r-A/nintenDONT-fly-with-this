// Runs the stitching beside the radio, so that the chip never waits for it. Pieces are kept in order; at most 3 wait.
#pragma once
#include "inherit.h"
#include "fade.h"
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <condition_variable>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include "direct.h"
#include "stitch.h"
class StitchWorker {
 public:
  explicit StitchWorker(Stitcher &s) : _s(s), _t([this] { run(); }) {}
  ~StitchWorker() { { std::lock_guard<std::mutex> l(_m); _stop = true; } _cv.notify_all(); _t.join(); }
  void push(Piece &&p, double shift) { std::unique_lock<std::mutex> l(_m); _cv.wait(l, [&] { return _q.size() < 3 || _stop; }); _q.push_back({std::move(p), shift}); _cv.notify_all(); }
  void drain() { std::unique_lock<std::mutex> l(_m); _cv.wait(l, [&] { return (_q.empty() && !_busy) || _stop; }); }   // before a retune or reset
 private:
  struct Job { Piece p; double shift; };
  void run() { std::unique_lock<std::mutex> l(_m); for (;;) { _cv.wait(l, [&] { return _stop || !_q.empty(); }); if (_stop) return; Job j = std::move(_q.front()); _q.pop_front(); _busy = true; l.unlock(); _s.add(j.p, j.shift); l.lock(); _busy = false; _cv.notify_all(); } }
  Stitcher &_s; Mutex _m; std::condition_variable _cv; std::deque<Job> _q; bool _busy = false, _stop = false; std::thread _t;
};

// Pieces from Chip::stream(): unpacked and searched for syncs on several cores, placed in order. Never makes the radio wait:
// when all are busy the oldest waiting piece is dropped. level: what the gain and antenna choice need, called in order.
class StreamPool {
 public:
  using Level = std::function<void(const Piece &, int cut, double power)>;
  StreamPool(Stitcher &s, Direct &d, int threads, Level f) : _s(s), _d(d), _f(std::move(f)) { for (int i = 0; i < threads; i++) _t.emplace_back([this] { run(); }); }
  ~StreamPool() { { std::lock_guard<std::mutex> l(_m); _stop = true; } _cv.notify_all(); for (auto &t : _t) t.join(); }
  void push(Chip *c, const Raw &r, double shift) { std::lock_guard<std::mutex> l(_m); if (_q.size() >= 34) { _q.pop_front(); dropped++; } _q.push_back({c, r, shift}); _cv.notify_all(); }
  void drain() { std::unique_lock<std::mutex> l(_m); _q.clear(); _cv.wait(l, [&] { return _busy == 0 || _stop; }); }
  std::atomic<int> dropped{0}, lost{0}, lost_late{0};      /* lost_late: the chip had written over them by then */ std::atomic<int64_t> us[4] = {};/* unpack, measure, wait for the turn, draw */ std::atomic<bool> direct{true};
 private:
  Mutex _turn;                    // one at a time through the lock
  struct Job { Chip *c; Raw r; double shift; };
  void run() {
    setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), -10);      // before the browser: a field decoded late is a field shown late
    Piece p; Direct::Work w; std::unique_lock<std::mutex> l(_m);
    for (;;) {
      _cv.wait(l, [&] { return _stop || !_q.empty(); }); if (_stop) return;
      const Job j = _q.front(); _q.pop_front(); const uint64_t me = _taken++; _busy++; l.unlock();
      const auto ck = _s.clock();
      if (ck.ok && direct) {                                     // each line drawn once; only the lock is kept in order
        const double fs = 20 * j.r.rate; Sync y; auto tk = std::chrono::steady_clock::now(); auto lap = [&](int i) { const auto n = std::chrono::steady_clock::now(); us[i] += std::chrono::duration_cast<std::chrono::microseconds>(n - tk).count(); tk = n; }; j.c->unpack(j.r, p, true); lap(0); if (g_fade.on()) { if (g_fade.lost(p.t)) { thread_local uint32_t q = 1; for (auto &c : p.x) { q = q * 1664525 + 1013904223; c = cf(float(int8_t(q >> 24)), float(int8_t(q >> 16))); } } else if (g_fade.over(p.t) && g_fade.jump) _s.jolt(); } double pw = 0; for (size_t i = 0; i < p.x.size(); i += 4) pw += std::norm(p.x[i]); pw /= double(p.x.size() / 4);
        lost_late += j.c->stale(j.r); const bool ok = _d.measure(p, fs, j.shift, ck, w, y); lap(1);
        if (ok && !ck.wide && j.r.at >= 0 && p.x.size() > 12000) j.c->learn(y.period_us / ck.P);
        // No order here: the lock follows a piece from before the last one just as well, and waiting left cores idle.
        bool on; { std::lock_guard<std::mutex> k(_turn); lap(2); _f(p, j.r.cut, pw); const auto c0 = _s.clock(); const auto got = _s.track(p.t, y); on = got != Stitcher::Miss; if (got >= Stitcher::Back) _d.check(got == Stitcher::Moved);
          if (static const char *dl = getenv("SWRX_DUMPLOST"); dl) { static int miss = 0, dn = 0; static FILE *df = fopen(dl, "wb"); miss = on ? 0 : miss + 1; if (df && miss > 60 && dn < 24) { const double h[6] = {p.t, ck.T0, ck.P, fs, double(p.x.size()), double(j.r.at)}; fwrite(h, 8, 6, df); fwrite(p.x.data(), 8, p.x.size(), df); fflush(df); dn++; } }
          if (static const bool lg = getenv("SWRX_TRACK"); lg) { static int k = 0; if (++k > 3000 && k < 3400) fprintf(stderr, "T %d turn %u t %.0f n %zu ok %d on %d err %.2f was %.2f wide %d grid %.4f line %d\n", k, j.r.turn, p.t, p.x.size(), ok, on, ok ? std::remainder(p.t + y.at_us - c0.T0, c0.P) : 0., std::remainder(ck.T0 - c0.T0, c0.P), ck.wide, c0.P, int(((c0.N0 + llround((p.t - c0.T0) / c0.P) - _d.top) % 525 + 525) % 525)); } }
        l.lock(); _next++; _cv.notify_all(); l.unlock();
        if (ok && on) _d.draw(p, fs, ck, w); else { lost++; if (static const bool lg = getenv("SWRX_LOST"); lg) { const double T = p.t + y.at_us; fprintf(stderr, "L %.0f n %zu off %d ok %d err %.2f period %.4f grid %.4f\n", p.t, p.x.size(), j.r.off, ok, ok ? std::remainder(T - ck.T0, ck.P) : 0., y.period_us, ck.P); } } lap(3);
        l.lock(); _busy--; _cv.notify_all(); continue;
      }
      j.c->unpack(j.r, p); double pw = 0; for (size_t i = 0; i < p.x.size(); i += 4) pw += std::norm(p.x[i]); pw /= double(p.x.size() / 4);
      const Sync s = Stitcher::prep(p, j.shift, _s.std_force());
      l.lock(); _cv.wait(l, [&] { return _next >= me; }); l.unlock(); std::unique_lock<std::mutex> turn(_turn);
      if (static const char *d = getenv("SWRX_DUMP"); d) { static FILE *f = fopen(d, "wb"); static int k = 0; if (f && k < 160) { if (++k > 60) { const uint32_t m = uint32_t(p.x.size()); fwrite(&p.t, 8, 1, f); fwrite(&m, 4, 1, f); fwrite(p.x.data(), 8, m, f); } if (k == 160) fclose(f); } }
      _f(p, j.r.cut, pw); _s.put(p, s, j.shift); turn.unlock();
      l.lock(); _next++; _busy--; _cv.notify_all();
    }
  }
  Stitcher &_s; Direct &_d; Level _f; Mutex _m; std::condition_variable _cv; std::deque<Job> _q; uint64_t _taken = 0, _next = 0; int _busy = 0; bool _stop = false; std::vector<std::thread> _t;
};
