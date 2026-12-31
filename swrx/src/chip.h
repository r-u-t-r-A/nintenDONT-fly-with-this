// The patched BCM4356 (fw-patch, phases 7 and 8) through brcmfmac's nl80211 vendor command. Same messages as tools/fpv_ioctl.py.
#pragma once
#include "inherit.h"
#include <thread>
#include <condition_variable>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>
struct Piece {
  std::vector<std::complex<float>> x;   // 20 MS/s, chip units, the receiver's own offset taken off
  double clipped = 0;        // share of samples at the converter's limit
  double t = 0;              // chip microseconds at the start (unwrapped)
  int core = 0;
  int took = 0;              // us from t to the end by the chip's clock
  bool bad = false;          // the chip did not take the sample rate (some 2 % do that): no samples, ask again
};
// A piece the chip sent straight into memory (stream()): still in there, to be unpacked by any thread.
struct Raw { long at = -1; int off = 0; int slot = 0, words = 0, skip = 2; double t = 0; int core = 0, cut = 0; double rate = 1; int hole_at[6] = {}, hole[6] = {}, holes = 0; uint32_t turn = 0; };   // at >= 0: the bytes from there on, off words into the first frame, instead of a slot   // hole: words the recorder wrote where no packet of ours lay
class Chip {
 public:
  explicit Chip(const std::string &ifname);
  ~Chip();
  void prepare();                          // awake, power save off; throws unless the patched firmware answers
  // Exact receive frequency, 5645-5925 MHz. False: the synthesizer did not settle. Throws when refused.
  bool tune(int mhz);
  unsigned chanspec();
  double rate() const { return _rate; }    // what the chip samples at here, over 20 MS/s; capture() evens it out
  int slow = 4;                            // receive resampler, in halves of its normal step: 4 = 20 MS/s
  // samples (20 MS/s, up to 20480) from one antenna, starting at chip time when (us, same clock as Piece::t; < 0: at once).
  // gain_cut: steps below the firmware's initial gain. late: us after when that it really started.
  void capture(int core, int samples, int gain_cut, double when, Piece &out, double *late = nullptr);
  // Straight into memory (firmware phase 8 and kmod/swdma): about 0.74 ms of signal in 1.4 ms. False: nothing recorded this time.
  bool can_stream() const { return _map != nullptr; }
  // Up to 1 + more pieces, back to back. plan(earliest, us): when a piece of that length had best start, not before `earliest`; < 0: at once.
  // taken(t, us): it did start then.
  using Plan = std::function<double(double, double)>; using Taken = std::function<void(double, double)>;
  int stream(int core, int gain_cut, int more, const Plan &plan, const Taken &taken, Raw *out);
  // One long recording (firmware op 15), up to the visible part of a TV field, without a break but where the packet buffers' order jumps.
  // field(earliest): when to start (< 0: at once) and how long, in us. It comes cut into pieces that overlap by a line, so that none is lost.
  // Falls back to stream() where the buffers' order is too broken up.
  struct Span { double start, us, sync = -1, line = 0; /* when some line's sync begins, and a line's length: breaks go there */ }; using Field = std::function<Span(double)>;
  static constexpr int kLongPieces = 32;
  int long_stream(int core, int gain_cut, int most, const Field &field, const Plan &plan, const Taken &taken, Raw *out);
  // Pieces of a long recording that have arrived while it still runs go here, from a thread of its own; long_stream() returns only the rest.
  void on_piece(std::function<void(const Raw &)> f) { _piece = std::move(f); }
  std::atomic<int> early{0};
  bool stale(const Raw &r) const { return r.at >= 0 && _lturn.load() - r.turn >= 3; }      // read too late: its memory was in use again
  std::atomic<uint32_t> _lturn{0};
  // The rate the chip states is up to 0.1 % off, a microsecond over a piece. line: how long the TV lines came out over what they are.
  void learn(double line) { const double e = line - 1; if (std::abs(e) < .003) { const double f = _fine; _fine = std::min(1.004, std::max(.996, f * (1 + .01 * e))); } }
  std::atomic<double> _fine{1};
  double clock_offset() const { return _call; }          // its time minus now_s(), us; right to some 0.3 ms
  double mark[4] = {};      // for SWRX_LATE: when main was how far, us
  int long_pass = 0, long_fast = 0, long_stalls = 0, long_n = 0, long_late = 0; double long_us = 0;                   // for the log: pauses, and us recorded
  double late_us = 0, wait_us = 0; int late_n = 0;          // for the log
  void quiet(bool on);                     // hear no wifi packets: they would disturb the order of the chip's packet memory
  void unpack(const Raw &r, Piece &out, bool as_sampled = false) const;             // thread safe; the slot is used again kSlots pieces later
  static constexpr int kSlots = 32;
  double earliest() const;                 // chip time a capture asked for now could start at
  static constexpr int kMaxCut = 9;
 private:
  std::vector<uint8_t> io(uint32_t cmd, const void *in, size_t nin, size_t nout);
  std::vector<uint8_t> req(uint8_t cmd, const std::vector<uint8_t> &body, uint8_t ver);
  void setvar(const char *name, uint32_t v);
  struct Shot { long base = 0; int frames = 0, core = 0, cut = 0; double rate = 1, mhz = 20, t0 = 0; uint32_t turn = 0, last = 0; const Taken *taken = nullptr; };
  struct Cut { int seg = 0, b = 0, seen = 0; long avail = 0; };
  int cut_up(const Shot &s, Cut &c, uint32_t turns, const uint32_t *ev, bool done, Raw *out, int room) const;
  static int mark_at(int k, int frames) { return std::min(64 * k + 8, frames - 2); }      // the frames that carry a mark until the chip's data comes
  void follow(); std::function<void(const Raw &)> _piece; std::thread _fth; Mutex _fm; std::condition_variable _fcv; Shot _shot; Cut _cut; bool _run = false, _fstop = false; const volatile uint32_t *_ram = nullptr;
  int _fd = -1; uint16_t _fam = 16; uint32_t _seq = 1; int _idx = 0;
  bool _have_t = false; uint32_t _t_last = 0; double _t_hi = 0;
  double _lead = 0;                        // chip time minus host time of a request that starts at once
  double _rate = 1; bool _probe = false; std::vector<std::complex<float>> _raw;
  uint8_t _g0[14] = {};
  void open_map(); void gains(int cut, uint8_t *g) const;
  const uint8_t *_map = nullptr; uint32_t _bus = 0; int _mfd = -1, _slot = 0, _round = 0;
  void map_buffers(); std::vector<int> _buf; int _odd = 0; int run(int at, Raw *holes) const;   // the packet buffers in the order they are handed out
  std::vector<std::pair<int, int>> _runs; int _lslot = 0; double _lfirst = 350;      // buffers that follow each other: first, last
  double _call = 0, _first = 420, _gap = 380;              // chip time minus host time; us from a call to its first piece, and from one piece to the next
  bool _known = false, _held = false; int _v = 0;               // where the next piece will lie in the chip's packet memory
};
double now_s();
