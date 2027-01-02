// Made-up HDZero, as the front end reads it, sampled and packed as the Switch sends it.
#pragma once
#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "rate.h"
#include "stream.h"

namespace rx {

struct SynthSpec {
  double rate = 24.8e6;      // what the recorder is said to give
  double ppm = 0;            // and how far off it really is
  int frames = 12;           // video frames; the stream starts `lead` symbols before the first
  int lead = 40;
  double snr_db = 30;        // in the signal's own band (23.4 MHz), white over the input's whole band; >= 200: none
  double carrier_hz = 5e3;   // where the carrier is against the tuning
  double level = 180;        // rms of the 12-bit samples
  double droop_db = 0;       // what the receive filter takes off the outermost carriers (0 at 7 MHz, signal and noise alike)
  double echo = 0;           // a second path, this strong, 0.3 us later
  double gap_every = 0;      // input samples between restarts of the recorder (0: none)
  double gap_us = 2.0, gap_jitter_us = 0;   // lost at each
  double gap_told_us = -1;   // what the receiver is told (-1: the truth)
  double pair = 0;           // a second restart so many samples after each (the Switch: a run of 384)
  double stall_every = 0, stall_us = 150;   // the recorder rests, samples between; told by a timer of 1 us
  uint32_t seed = 1;
  std::vector<std::string> osd;   // the flight controller's screen, 18 lines of up to 50 characters, sent as the transmitter does; none: noise there
  bool damage = true;        // bits 8-11 of Q of each frame's first word zeroed
};

struct Synth {
  std::vector<uint8_t> data;                 // 128-byte frames
  std::vector<Gap> gaps;                     // as told
  std::vector<double> lost;                  // the truth, samples
  double true_rate = 0;
  std::vector<std::vector<uint8_t>> cells;   // per video frame: hdz::STREAM cells (4 bits)
  std::vector<std::vector<int16_t>> carrier; // and the carrier each went on
};

Synth make_synth(const SynthSpec &s);

}  // namespace rx
