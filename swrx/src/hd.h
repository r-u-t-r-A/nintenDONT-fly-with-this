// HDZero, the digital half: hdzero/ (the chip's continuous recordings, firmware op 17, and the decoder) as the radio thread uses it.
// While one of these exists nothing else may talk to the chip. All calls from one thread; pictures come on another.
#pragma once
#include <atomic>
#include <complex>
#include <cmath>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "inherit.h"
namespace rx { class Chip; struct Dev; struct Ring; struct Stats; }
class Hd {
 public:
  static constexpr int W = 960, H = 720; static constexpr double kPictures = 59.94;
  using Px = std::shared_ptr<std::vector<uint32_t>>; using OnPicture = std::function<void(Px &px)>;      // R, G, B, 255. Moved away: the next one goes into buffer()'s
  std::function<Px()> buffer;              // set before watch(); none: always the same one
  // The chip is stuck, or may be: ask nothing more of it. The Switch has to be restarted.
  struct Stuck : std::runtime_error { using std::runtime_error::runtime_error; };
  Hd(const std::string &ifname, OnPicture f); ~Hd();      // takes 2.5 s: the chip's power-up
  Hd(std::unique_ptr<rx::Dev> d, OnPicture f, double settle);   // for the tests: a stand-in for the chip
  void watch(int mhz, int ant);            // ant: 0, 1, or -1: the better one. Half a second; then pictures come
  void stop();
  struct Heard { double quality = 0, snr = -99, level = 0; int ant = 0; };      // quality: how much of it is HDZero, 0..1
  Heard listen(int mhz);                   // for the scan: both antennas
  struct Now { bool lock = false; double snr = NAN, evm = 0, fps = 0, level = 0, mhz = 0; int ant = 0, cut = 0; uint64_t pictures = 0, lost = 0; double behind = 0; };      // behind: ms of signal waiting for the decoder
  Now tick(int ant);                       // some 20 times a second while watching: gain and antenna. Throws what stopped the threads
  bool samples(std::vector<std::complex<float>> &x, double &rate) const;      // the newest, in swrx's chip units: for the spectrum
  // The gain's rule, apart from the chip so that it can be tried out: steps to take off (+) or give back (-) at this level
  struct Agc { double slow = 0; int calm = 0; int step(double level, int cut, int most); void reset() { slow = 0; calm = 0; } };
 private:
  Heard hear(double ms); void close();
  std::unique_ptr<rx::Dev> _dev; std::unique_ptr<rx::Chip> _chip; std::unique_ptr<rx::Ring> _ring; OnPicture _f; Px _px;
  std::atomic<bool> _stop{false}, _dead{false}; std::thread _w, _r; mutable Mutex _m; std::exception_ptr _err; Now _now; uint64_t _seen = 0, _n = 0; bool _new = false;
  Agc _agc; double _bad = 0, _moved = 0, _changed = 0, _score[2] = {-99, -99}; uint64_t _p0 = 0; double _t0 = 0;
};
