// The quick way from a piece to the screen: every received line is demodulated once and drawn straight into the picture.
// Needs the Stitcher's lock (where in the frame a time lies); NTSC only. Any number of threads may draw at once.
#pragma once
#include "inherit.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <vector>
#include "flow.h"
#include "stitch.h"
class Direct {
 public:
  static constexpr int W = 720, H = 480;
  void reset();
  // x: a piece as sampled (fs MHz), the receiver's offset gone, restore_centre() not yet done. sync: what the lock needs of it. False: no line syncs near where they should be.
  struct Work { std::vector<float> d, y, mr, mi, cs, sn; double a0 = 0, per = 0; float tip = 0, blank = 0; int n = 0; };   // one per thread
  bool measure(const Piece &p, double fs, double shift_mhz, const Stitcher::Clock &k, Work &w, Sync &sync) const;
  void draw(const Piece &p, double fs, const Stitcher::Clock &k, Work &w);
  // When a piece of us microseconds had best start, not before t_min: where it renews the rows that have waited longest.
  double plan(const Stitcher::Clock &k, double t_min, double us) const;
  // Is top still right? Until the vertical sync has been seen twice, recordings reach over it. unknown: no picture before that.
  void check(bool unknown); std::atomic<bool> search{false};
  Chip::Span field(const Stitcher::Clock &k, double t_min) const;    // the visible part of the next field, or what is left of this one
  void taken(const Stitcher::Clock &k, double t, double us);         // it is on its way to draw()
  struct Wait { double mean, p99, most; }; Wait waits();             // ms between two renewals of a row, since the last call
  // Waits until a field not yet returned is drawn to its last line (true), at most ms. begin: the field's first visible line, radio time.
  bool wait_field(double ms, double *begin);
  void copy(uint8_t *rgba);                                         // the picture as it is now; fast: older rows moved to where they belong by now
  Flow flow;
  double refresh_s(double t_now) const, coverage(double t_now) const;     // of the picture's rows
  std::atomic<bool> colour{true}, fast{true}, mend{true}; /* mend: move old rows along with the picture; costs a core, not worth it once most lines arrive */ std::atomic<int> top{-1}; std::atomic<float> burst{0}; std::atomic<double> newest{0}; std::atomic<int> drawn{0}, fresh{0}, got{0}, by_row[H] = {};      /* fresh: without those drawn twice, where two pieces overlap */
 private:
  void vote(int line);
  mutable std::atomic<int> _odd{0}; int _tries = 0;
  std::vector<uint32_t> _px = std::vector<uint32_t>(W * H, 0xff000000u); std::vector<double> _t = std::vector<double>(H, -1e18);
  std::vector<double> _due = std::vector<double>(H / 2, -1e18); Mutex _wm; std::vector<float> _waits;      // when each pair of rows is or will be renewed: the radio thread's
  struct Field { double t = -1e18, at = 0; int n = 0; bool last = false, out = false; }; Field _f[4]; Mutex _fm; std::condition_variable _fcv; void drew(double begin, int lines, bool last);
  Mutex _m; int _votes[4] = {-1, -1, -1, -1}, _nv = 0; std::atomic<float> _tip{0}, _blank{0};
};
void restore_centre(std::vector<cf> &x, double fs);
struct Centre { float p, k, R; };                 // its numbers for these samples; p = k = 0: too weak, leave them
Centre centre_of(const cf *x, size_t n, double fs);
