// A stand-in for the chip, for tests on a PC: op 11, 12, 13 and 17 with replies, live words, starts, marks' place and
// old memory as the firmware leaves them, in real time. After fw-patch/model/e40_test.py.
#pragma once
#include <random>

#include "chip.h"

namespace rx {

struct FakeSpec {
  std::vector<std::pair<int, int>> runs = {{132, 735}, {104, 106}};   // as on the Switch (a run of 384 words)
  double stall_every_ms = 0;      // the recorder rests 150 us
  int no_rate_every = 0;          // every so many recordings the chip does not take the rate
  int moved_every = 0;            // ... the frames lie elsewhere
  int dead_at = 0;                // at this recording the driver times out
  double pause_ms = 15;           // what a command takes besides recording
  bool filter = true;             // it knows the wider receive filter; false: an older image, which refuses the request for it
  bool cached = true;             // the kernel module offers the memory by way of the cache
  double late_us = 300;           // the count of frames runs ahead of their arrival by up to this
  uint32_t seed = 7;
};

class FakeDev : public Dev {
 public:
  // air: what is on the air, one int16 I, Q pair per sample of the recorder, 30 in 128 bytes, no gaps, nothing damaged
  FakeDev(const std::vector<uint8_t> &air, double rate, double ratio, FakeSpec s);
  std::vector<uint8_t> io(uint32_t cmd, const void *in, size_t nin, size_t nout) override;
  void begin();                   // the air starts now
  double left() const;            // seconds of air
  std::vector<std::string> faults;
  std::vector<double> lost;       // samples, at every restart; -1: a recording begins
  bool held = false;
  int width = -1;                 // the filter asked for last, 9 bits; -1: none
  int asked_after_death = 0;
 private:
  uint32_t phys(uint64_t v) const { v %= buf_.size() * 128; return 0x5000 + 128 * uint32_t(buf_[v / 128]) + uint32_t(v % 128); }
  uint32_t sample(int64_t i) const { uint32_t w = 0; if (i >= 0 && size_t(i) < n_air_) std::memcpy(&w, &air_[size_t(i) / 30 * 128 + size_t(i) % 30 * 4], 4); return w; }
  void set(uint32_t a, uint32_t v) { ram_[(a - PAGE) >> 2] = v; }
  double us() const;
  const std::vector<uint8_t> &air_;
  size_t n_air_;
  double rate_, ratio_, t0_ = 0;
  FakeSpec s_;
  std::vector<int> buf_;
  std::vector<uint32_t> mem_;
  volatile uint32_t ram_[1024] = {};
  uint64_t v_ = 777;
  int n17_ = 0;
  bool dead_ = false;
  std::mt19937 g_;
};

}  // namespace rx
