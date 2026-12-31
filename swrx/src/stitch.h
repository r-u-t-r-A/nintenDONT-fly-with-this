// Short captures -> one video frame of IQ that is always complete, for a decoder that wants an unbroken signal.
// Each piece's own line sync and the chip's clock tell which of the frame's 525 / 625 lines it holds.
#pragma once
#include "inherit.h"
#include <atomic>
#include <complex>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>
#include "chip.h"
using cf = std::complex<float>;
struct Sync { bool ok = false; double at_us = 0, period_us = 0; float depth = 0, tip = 0, blank = 0; bool pal = false; };
class Stitcher {
 public:
  static constexpr double kFs = 20.0;               // samples per us
  void reset();
  void set_std(int s) { _std_force = s; reset(); }  // 0 auto, 1 NTSC, 2 PAL
  bool add(const Piece &p, double shift_mhz);       // one thread at a time; true: placed in the frame
  static Sync prep(Piece &p, double shift_mhz, int std_force);      // the part of add() that threads can do side by side
  bool put(const Piece &p, const Sync &s, double shift_mhz);        // the rest, in order
  // For a decoder of its own (direct.h): line N0 starts at T0, period P. track(): a piece's syncs keep that lock, in order.
  struct Clock { bool ok = false; double T0 = 0, P = 0; int64_t N0 = 0; bool wide = false, lost = false; };      // wide: several pieces missed it, so look further around; lost: anywhere in the line
  Clock clock() const { std::lock_guard<std::mutex> l(_m); return {_locked && !_pal, _T0, _P, _N0, _miss > 4, _miss > kLost}; }
  static constexpr int kLost = 12;                  // pieces without syncs, 15 ms
  bool lost() const { return _miss > 60; }          // for the eye: no picture
  void jolt() { std::lock_guard<std::mutex> l(_m); _T0 += _P * (rand() % 1000) * 1e-3; _N0 += rand() % 525; }      // test: as if the camera had started anew
  // Miss: that piece is not on the grid. Back: after a loss, where it was; Moved: somewhere else, which line is which is not known then.
  enum Track { Miss, On, Back, Moved }; Track track(double t, const Sync &s);
  int std_force() const { return _std_force; }
  void set_dense(bool d) { _dense = d; }            // hundreds of short pieces a second: count misses accordingly
  static Sync find_sync(const std::vector<cf> &x, double shift_mhz, int std_force);
  bool locked() const { return _locked; }
  bool pal() const { return _pal; }
  int lines() const { return _pal ? 625 : 525; }
  double coverage() const; double refresh_s() const;   // share of lines held; age spread of the picture
  size_t frame_len() const { return _buf.size(); }
  // NTSC's colour carrier turns by half a cycle from one frame to the next, so every second pass over the frame reads
  // a copy with the colour turned: at runs over 2 * frame_len(), and wraps.
  void copy(size_t at, cf *out, size_t n);
  void set_colour(bool on) { _colour = on; }
  float burst() const { return _burst; }            // how steady the last piece's colour burst was, 0-1
  double line_us() const { return _P; }
  // The chip time to start the next piece at, not before t_min, so that it renews the most staleness per time spent.
  // Pieces hold whole lines: 16 (NTSC) or 15 (PAL). -1: not locked, start at once.
  double plan(double t_min, double cycle_us);
  void unplan();                                    // the last planned piece will not come
  int last_placed() const { return _placed; }       // lines the last piece renewed
  void print_stale() const;
  // Fast: a line renews its neighbour in the other field too. Twice as quick, half the detail from top to bottom.
  void set_fast(bool f) { _fast = f; }
  int field_top() const { return _v0; }             // the line where the vertical sync starts that begins with a line; -1: not known
  void set_short(bool s) { _short = s; }            // the chip's memory holds a line less where it samples faster
  int piece_lines() const { return _pal || _short ? 15 : 16; }
  int piece_samples() const { return _pal ? 19264 : _short ? 19130 : 20400; }
 private:
  void acquire(); void place(const std::vector<cf> &x, double t0, double t_line);
  struct Seen { double t; bool pal; };
  std::deque<Seen> _seen;
  std::atomic<bool> _locked{false}, _pal{false}, _short{false}, _fast{false}; std::atomic<int> _v0{-1}; int _vcheck = 0, _vmiss = 0; float _mid = 0;
  int find_top() const; int twin(int slot) const;   // -1: none
  double _cT = 0; int _agree = 0, _settle = 0;      // a place outside the grid counts when three pieces agree on it
  std::atomic<int> _miss{0}; std::atomic<bool> _dense{false}; int _std_force = 0, _placed = 0, _tries = 0; double _scale = 1;
  double _P = 0, _T0 = 0, _Pf = 0; int64_t _N0 = 0;    // line _N0 starts at _T0; period _P; _Pf: the frame's own
  std::vector<cf> _buf, _odd; std::vector<float> _d; std::vector<cf> _z; std::atomic<bool> _colour{true}; std::atomic<float> _burst{0};
  bool chroma(const std::vector<cf> &x, double t0, double tl, double fs, double &w, double &beta);
  std::vector<double> _when, _due; double _t_new = 0, _planned = -1;   // when each line was renewed; the same with planned pieces counted
  mutable Mutex _m;
};
