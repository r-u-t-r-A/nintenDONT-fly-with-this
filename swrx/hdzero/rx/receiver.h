// The whole receiver: frames of the stream -> pictures. One stage a thread, as kepyur's watch_hdz.cpp:
//   input (copy, unpack, DC, resample, gaps) -> sync (FrontEnd::push_sync) -> equalize -> blocks on two threads
#pragma once
#include <atomic>
#include <functional>
#include <memory>

#include "../hdz/hdz.h"
#include "rate.h"
#include "stream.h"

namespace rx {

struct Options {
  double rate = 24.8e6;       // nominal input rate
  bool measure_rate = true;   // measure it from the signal before anything is decoded; false: `rate` is exact
  double follow_ppm = 15;     // once locked: take the front end's clock reading over into the rate when it is this far off (0: never)
  FilterSpec filter;
  double gap_add = 0;         // added to every gap's length, input samples
  int gap_dirty = 16;         // samples before a gap that were never written, where the source does not say: zeros instead
  bool fit_first = true;      // fit the restoring of the frames' first words to the stream (false: the tables)
  bool profile = false;       // measure CPU time per stage
  bool align = true;          // measure each gap from the symbols' places before and after it
  double align_max = 60;      // and change it by this many samples at most
  int strips = 0;             // rows (8 lines each) given out at a time; 0: whole pictures
  bool wait = true;           // pictures wait for who takes them; false: the oldest goes (live)
  std::function<uint8_t *()> buffer;   // where the next picture is to go, W x H x 4 bytes, asked for once a picture; none: a place of its own
  double report_s = 1;        // seconds of signal between two calls of every_second
  int lift = 0;               // by how many steps of nice the stage that is never done early (sync) goes before the others
  bool threads = true;        // false: everything on the caller's thread (timings per stage)
};

struct Stats {
  double rate = 0;
  hdz::Status st{};
  double level = 0, first_wrong = 0;  // rms of Q in 12-bit units; share of first words restored wrongly (estimated)
  uint64_t measured_again = 0;
  uint64_t samples = 0, dirt = 0, skipped_frames = 0, dropped_blocks = 0, pictures = 0, rate_steps = 0;
  double copy = 0, unpack = 0, resample = 0, align = 0, measure = 0, sync = 0, equalize = 0, blocks = 0;  // CPU s
  double th_unpack = 0, th_input = 0, th_sync = 0, th_equalize = 0, th_blocks[2] = {};                                 // CPU s per thread
  std::vector<std::pair<double, double>> gaps;                                                         // told, used (samples)
};

// rgbx: 960 x 720 x 4 bytes, lines 8 * row0 .. 8 * row1 - 1 are new. cells: the picture stream they came from.
using PictureFn = std::function<void(const uint8_t *rgbx, int row0, int row1, const uint8_t *cells, size_t n_cells)>;

// Runs until the source ends or *stop.
Stats receive(Source &src, const Options &o, const PictureFn &on_picture, const std::atomic<bool> *stop = nullptr, const std::function<void(const Stats &)> &every_second = {});

double thread_cpu();

}  // namespace rx
