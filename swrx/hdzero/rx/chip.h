// The Switch's wifi chip as a source: firmware command 0x719 op 17, one long recording after another, into a Ring.
// The same as fw-patch/tools/e40.py, which is the reference for everything here. Receive only.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "stream.h"

namespace rx {

// The chip is stuck, or may be: nothing more may be asked of it, the driver must not be loaded again, the Switch must
// be restarted.
struct Stuck : std::runtime_error { using std::runtime_error::runtime_error; };
// The firmware or the driver said no. Nothing is stuck. code: errno
struct Refused : std::runtime_error { int code; Refused(const std::string &s, int c) : std::runtime_error(s), code(c) {} };

// What of the machine is needed: commands, the 4 MB of /dev/swdma, one page of the chip's RAM (from PAGE on, by BAR 2).
struct Dev {
  static constexpr uint32_t PAGE = 0x211000;
  virtual ~Dev() = default;
  virtual std::vector<uint8_t> io(uint32_t cmd, const void *in, size_t nin, size_t nout) = 0;  // throws Refused
  uint8_t *mem = nullptr;
  const uint8_t *cached = nullptr;         // the same memory through the processor's cache, if the kernel module offers it: many times quicker to read, but
                                           // old until refresh() has thrown away what the cache has of it. Nothing may be written there
  static void refresh(const uint8_t *p, size_t n);
  volatile uint32_t *ram = nullptr;
  uint32_t bus = 0;
};
std::unique_ptr<Dev> open_dev(const std::string &ifname);

struct ChipOptions {
  std::string ifname = "wlp1s0";
  int mhz = 5658, ant = 1, limit = 76;   // rate = 40 x ratio x 32 / limit; the chip says the ratio (1.4727 at 5658)
  std::vector<int> gains;                // 14, or none: as the firmware has them
  double ms = 1000;                      // of one recording; between two there is a gap of some 20 ms or more
  double ppm = 520;                      // how much faster the chip samples than it says
  int batch = 8, window = 350, threshold = 30;
  bool overlap = true;
  double settle = 2.2;                   // s, after powering up
  double sleep_every = 0, sleep_ms = 60; // test: the reader sleeps, every so many ms
};

struct ChipStats {
  std::atomic<uint64_t> streams{0}, overruns{0}, frames_lost{0}, starts{0}, missed{0}, stalls{0}, retries{0}, gaps_lost{0}, filled{0}, stale{0};   // stale: pieces that came old out of the cache, and were read again the slow way
  std::atomic<uint32_t> behind{0};       // most frames the reader was ever behind, of 32768
  std::atomic<int> least_lead{1 << 20};
  std::atomic<double> copy_s{0}, longest_ms{0}, pause_ms{0};   // copying; longest pass; longest time between two recordings
  std::atomic<bool> realtime{false};
};

class Chip {
 public:
  Chip(Dev &d, const ChipOptions &o) : d_(d), o_(o), ant_(o.ant), limit0_(o.limit) {}
  // Firmware there? Powered up, tuned, quiet; the packet buffers' order; 10 ms of recording for the rate. Returns the rate.
  double start();                        // open(), tune(), calibrate()
  // Recording after recording into `out`, until *stop. Gives the quiet back, whatever happens, unless the chip is stuck.
  void run(Ring &out, const std::atomic<bool> &stop);
  void finish();                         // start() without run()
  // For the app, which changes channels: open() once, then tune(), calibrate(), and run() or listen() as often as needed.
  void open();
  void tune(int mhz);
  double calibrate();                    // the rate here, and the resampler so that it is one the chip keeps up with
  void home();                           // the firmware's own channel again, and quiet given back
  // From the next recording on; the one under way is cut short. cut: steps down the ladder of gains(), 2-5 dB each
  void use(int ant, int cut);
  int antenna() const { return ant_; }
  int cut() const { return cut_; }
  static constexpr int MAX_CUT = 18;     // the whole ladder, some 55 dB
  // One recording of so many ms, as samples (+-1 = full scale) and the stretches between its gaps. False: none came of it
  bool listen(double ms, std::vector<int16_t> &re, std::vector<int16_t> &im, std::vector<std::pair<size_t, size_t>> &pieces);
  const ChipStats &stats() const { return st_; }
  double rate() const { return rate_; }
  bool wide() const { return wide_; }
  const std::vector<std::pair<int, int>> &runs() const { return runs_; }
 private:
  struct Reply { uint32_t x[27]; uint8_t tail[148]; };
  struct Shot { uint32_t total; uint32_t last_tsf; };
  class Follower;
  Reply cmd(int op, uint32_t total, uint32_t hint, const std::vector<std::pair<uint32_t, uint32_t>> &runs, uint32_t round, bool cfg);
  bool quiet(bool on);
  void tune();
  std::vector<int> gains() const;
  void learn();
  std::vector<int> round();
  uint32_t place(std::vector<std::pair<uint32_t, uint32_t>> &runs);
  bool one(uint32_t total, Ring *out, const std::atomic<bool> *stop);
  void say(const std::string &s) const;

  Dev &d_;
  ChipOptions o_;
  ChipStats st_;
  std::vector<int> buf_;
  std::vector<std::pair<int, int>> runs_;
  int64_t v_ = -1;                       // where the next frame will lie, in words of the round; -1: not known
  int at_ = 0, lap_ = 0;
  std::atomic<int> ant_{1}, cut_{-1};    // cut < 0: o_.gains
  const int limit0_;                     // as asked for: each channel begins with it again
  std::atomic<bool> next_{false};        // end this recording: the next one is asked for differently
  uint32_t n_ = 0, tsf_ = 0, limit_ms_ = 0;
  double rate_ = 0;
  bool wide_ = false;                    // the firmware has the wider receive filter
  // the stream as the receiver counts it
  uint64_t out_frames_ = 0;              // frames given to the ring
  uint64_t air_ = 0;                     // samples, those we were too slow for included
  StartClock clock_;
  double ended_at_ = 0;
};

}  // namespace rx
