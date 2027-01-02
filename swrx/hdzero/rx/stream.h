// The Switch's IQ stream (firmware command 0x719, op 15 and 17): frames of 128 bytes, 30 samples of int16 I, int16 Q
// (12 bits, sign extended) each, then 8 bytes of nothing.
#pragma once
#include <array>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace rx {

constexpr int FRAME_BYTES = 128, FRAME_SAMPLES = 30, RING_FRAMES = 32768;

// Frames -> I and Q as they were sampled, 12 bits. The first word of each frame arrives with bits 8-11 of Q
// zeroed; it is restored here, and only here, by hdz_restore.h: an interpolation from the 14 words on either side
// chooses among the 8 values the rest leaves. Its taps depend on the sample rate and the channel, so they are fitted
// to the stream itself: word 15 of a frame has the same 28 neighbours inside the frame and arrives whole. Until
// there is enough of it, the table nearest to the rate.
class Unpacker {
 public:
  explicit Unpacker(double rate);
  // Words that are no 12-bit samples (never written, or a mark of ours) become 0. Returns how many.
  size_t run(const uint8_t *frames, size_t n, int16_t *re, int16_t *im);
  void lost() { prev_.fill(0); }                 // the next frame does not follow the last one
  double level() const { return level_; }        // rms of Q in 12-bit units, over the last 1024 looked at
  double wrong() const { return wrong_; }        // share of first words restored wrongly: word 15 damaged and restored
  const int16_t *taps() const { return taps_; }
  int fits() const { return fits_; }
  bool fit = true;                               // false: only the tables
 private:
  void learn(const int16_t *q);                  // a frame's Q
  void solve();
  static constexpr int BACK = 16;                // words of the frame before that are kept (14 are read)
  std::array<int16_t, BACK> prev_{};             // its last Q
  alignas(16) int16_t taps_[16] = {};            // 14, and two that stay 0
  double a_[14][14] = {}, b_[14] = {};
  uint64_t n_ = 0;
  int eq_ = 0, bad_ = 0, seen_ = 0, fits_ = 0;
  double sq_ = 0, level_ = 0, wrong_ = 0;
};

// The mean of n samples of the 12 bits; and the mean taken off them, in the units that the resampler wants (rate.h UNIT)
float mean(const int16_t *x, size_t n);
void centre(int16_t *x, size_t n, float mean);

// The recorder stopped and went on: `lost` input samples (a fraction is fine) are missing before sample `at`
// (counted from the start of the stream, in samples that did arrive). Negative: known to be there, length not.
// bad: the samples before `at` that were never recorded (the frames are made all the same, with old memory in them);
// 0: not known.
// loose: how uncertain `lost` is against other gaps; what several close ones are measured to be off together is shared
// out by it.
// us, had, idle: what `lost` was worked out from: the chip's time from the start before to this one, and the samples it
// recorded and those it left out meanwhile. us < 0: not known, `lost` stands. The rate the chip gives is up to 0.05 %
// off, another way on every channel: 40 samples and more in the 3 ms between two restarts. So whoever knows the rate
// better works it out again (at_rate).
struct Gap {
  uint64_t at; double lost; int bad = 0; float loose = 1;
  double us = -1, had = 0, idle = 0;
  void at_rate(double rate);
};

// One start of the recorder as the firmware notes it: its number in the recording, the first new sample, the sample it
// had stopped at before, the chip's timer.
struct Start { uint32_t n; uint64_t first, stopped; uint32_t us; };

// The firmware keeps the last 16 starts, 25 ms of them: a reader that slept longer misses some. They come at the ends
// of the same few runs of packet memory round after round, so what is missing is put in by the last round, if it adds
// up to the sample with the next one known (it does not when the recorder rested in between).
class StartList {
 public:
  void add(const Start &s, double rate, std::vector<Start> &out);   // s, and before it what was missing, to out
  uint64_t filled() const { return filled_; }
 private:
  std::deque<Start> last_;
  uint64_t filled_ = 0;
};

// The recorder's starts -> gaps. Its timer has steps of 1 us (25 samples); restarts are
// all much alike, so what is near the usual loss is taken as that.
class StartClock {
 public:
  // first: new sample (on a count that goes on over everything lost on our side), stopped: where it had stopped
  Gap next(uint64_t first, uint64_t stopped, uint32_t us, double rate);
  bool any() const { return any_; }
  void forget() { any_ = false; }
  // us from stop to start. Measured: the two restarts of a round miss 73-93 samples together at 23.57 MS/s, on top of
  // the 16 + 1 words of packet memory that are left out at the ends of the runs: 2.1 each
  static constexpr double USUAL = 2.1, NEAR = 1.6;
 private:
  bool any_ = false;
  uint64_t first_ = 0;
  uint32_t us_ = 0;
};

// Where the frames come from.
class Source {
 public:
  virtual ~Source() = default;
  // Waits for frames, copies up to `max` of them to dst. 0: the stream is over. `skipped`: frames lost right before
  // these because the reader was too slow.
  virtual size_t read(uint8_t *dst, size_t max, uint64_t &skipped) = 0;
  // Gaps before sample `upto`, in order. Called after read() gave the samples up to there.
  virtual bool next_gap(uint64_t upto, Gap &g) = 0;
};

// A recording in memory. first: whole frames to leave out at the start (the two short ones). holes: frames (counted
// in the file) that were lost when it was made, [from, to).
class FileSource : public Source {
 public:
  using Holes = std::vector<std::pair<uint64_t, uint64_t>>;
  FileSource(std::vector<uint8_t> data, std::vector<Gap> gaps, int first = 0);
  FileSource(std::shared_ptr<const uint8_t> data, size_t frames, std::vector<Gap> gaps, int first, Holes holes) : data_(std::move(data)), frames_(frames), gaps_(gaps.begin(), gaps.end()), holes_(holes.begin(), holes.end()), at_(size_t(first)) {}
  size_t read(uint8_t *dst, size_t max, uint64_t &skipped) override;
  bool next_gap(uint64_t upto, Gap &g) override;
 private:
  std::shared_ptr<const uint8_t> data_;
  size_t frames_;
  std::deque<Gap> gaps_;
  std::deque<std::pair<uint64_t, uint64_t>> holes_;
  size_t at_;
};

// What tools/e40.py wrote: OUT.frames and OUT.json.
struct Recording {
  double rate = 0, samples = 0;
  std::vector<std::array<double, 4>> starts;  // number, first new sample, stopped at, timer us
  FileSource::Holes lost;
  std::vector<Gap> gaps() const;
};
Recording read_e40(const std::string &json);
// What Ring::save wrote: the gaps, from PATH.txt
struct RingFile { double rate = 0; std::vector<Gap> gaps; };
RingFile read_ring(const std::string &txt);
std::shared_ptr<const uint8_t> map_file(const std::string &path, size_t &size);

// A ring in ordinary memory, one writer, one reader, no locks (the writer runs at real-time priority). The writer
// only ever raises `written`, the number of frames in place since the start, and announces a gap BEFORE raising
// `written` past it.
struct Ring {
  explicit Ring(uint32_t n = RING_FRAMES) : mem(size_t(n) * FRAME_BYTES), frames(n) {}
  std::vector<uint8_t> mem;
  const uint32_t frames;
  std::atomic<uint64_t> written{0}, taken{0};   // taken: by the reader, for who wants to know how far behind it is
  std::atomic<bool> end{false};
  bool gap(Gap g);                     // false: no room (the reader is stuck); it is lost
  bool take_gap(uint64_t upto, Gap &g);
  // The newest `n` frames (fewer, if the writer could run over them) to PATH.ring, and their gaps to PATH.txt, for read_ring.
  // While the writer goes on: how many frames were written, 0 if it failed
  uint64_t save(const std::string &path, double rate, uint64_t n) const;
 private:
  static constexpr size_t GAPS = 4096;
  Gap gaps_[GAPS] = {};
  std::atomic<size_t> in_{0}, out_{0};
};

class RingSource : public Source {
 public:
  // guard: frames the writer may be ahead of `written` (being written now); never read those that close behind it
  explicit RingSource(Ring &r, uint32_t guard = 1024) : r_(r), guard_(guard), most_(r.frames - guard), on_(r.frames / 8) {}
  // Live: never further behind than `most` frames; then on at `on` frames behind
  void hurry(uint32_t most, uint32_t on) { most_ = std::min(most, r_.frames - guard_), on_ = std::min(on, most_ / 2); }
  size_t read(uint8_t *dst, size_t max, uint64_t &skipped) override;
  bool next_gap(uint64_t upto, Gap &g) override { return r_.take_gap(upto, g); }
  uint64_t lost() const { return lost_; }
  uint64_t deepest() const { return deepest_; }  // most frames that ever waited
 private:
  Ring &r_;
  uint32_t guard_, most_, on_;
  uint64_t at_ = 0, lost_ = 0, deepest_ = 0;
};

}  // namespace rx
