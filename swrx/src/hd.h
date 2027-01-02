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
namespace rx { class Chip; class OsdPainter; struct Dev; struct Ring; struct Stats; }
class Hd {
 public:
  static constexpr double kPictures = 59.94;      // 720p60, until the signal says another
  using Px = std::shared_ptr<std::vector<uint32_t>>; using OnPicture = std::function<void(Px &px, int w, int h)>;      // R, G, B, 255: 960 x 720, or as the transmitter's mode has it. Moved away: the next one goes into buffer()'s
  std::function<Px()> buffer;              // set before watch(); none: always the same one
  bool osd_font(const std::string &bmp);   // before watch(): the flight controller's OSD is drawn into the pictures with it, while `osd` says so
  std::atomic<bool> osd{true};
  // The chip is stuck, or may be: ask nothing more of it. The Switch has to be restarted.
  struct Stuck : std::runtime_error { using std::runtime_error::runtime_error; };
  Hd(const std::string &ifname, OnPicture f); ~Hd();      // takes 2.5 s: the chip's power-up
  Hd(std::unique_ptr<rx::Dev> d, OnPicture f, double settle);   // for the tests: a stand-in for the chip
  void watch(int mhz, int ant);            // ant: 0, 1, or -1: the better one. Half a second; then pictures come
  void stop();
  struct Heard { double quality = 0, snr = -99, level = 0; int ant = 0; };      // quality: how much of it is HDZero, 0..1
  Heard listen(int mhz);                   // for the scan: both antennas
  // behind: ms of signal waiting for the decoder. full: pictures a second the transmitter sends. bad: per cent of the blocks received badly, hidden or not
  struct Now { bool lock = false; double snr = NAN, evm = 0, fps = 0, level = 0, mhz = 0; int ant = 0, cut = 0; uint64_t pictures = 0, lost = 0; double behind = 0; double full = kPictures, bad = 0; const char *mode = "720p60"; double copy = 0; uint64_t stale = 0;      // copy: s the reader has spent copying
    uint64_t locks = 0, dropped = 0, held = 0; };
  static std::string why(const Now &n, const Now &before);      // no pictures since `before`: what for, as far as the decoder knows
  // Which antenna to go to (the same one: stay), apart from the chip as Agc. Pictures are right down to some -15 dB. Worse for half a second: the other one, and back if that is no better
  struct Ants { double score[2] = {-99, -99}, bad = 0, moved = 0, gained = 0; int step(double t, int a, bool lock, double evm, bool pictures); void gain(double t) { gained = t; } };
  Now tick(int ant);                       // some 20 times a second while watching: gain and antenna. Throws what stopped the threads
  bool samples(std::vector<std::complex<float>> &x, double &rate) const;      // the newest, in swrx's chip units: for the spectrum
  // The gain's rule, apart from the chip so that it can be tried out: steps to take off (+) or give back (-) at this level
  struct Agc { double slow = 0; int calm = 0; int step(double level, int cut, int most); void reset() { slow = 0; calm = 0; } };
 private:
  Heard hear(double ms); void close();
  std::unique_ptr<rx::Dev> _dev; std::unique_ptr<rx::Chip> _chip; std::unique_ptr<rx::Ring> _ring; std::unique_ptr<rx::OsdPainter> _osd; OnPicture _f; Px _px;
  std::atomic<bool> _stop{false}, _dead{false}; std::thread _w, _r; mutable Mutex _m; std::exception_ptr _err; Now _now; uint64_t _seen = 0, _n = 0; bool _new = false;
  void dump(double t); std::thread _save; int _saved = 0; double _pic = 0;
  Agc _agc; Ants _ants; double _changed = 0, _locked = 0; uint64_t _p0 = 0; double _t0 = 0;
};
