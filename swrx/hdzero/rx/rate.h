// Any input rate -> 27 MS/s, the gaps filled, and the measuring of both.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rx {

using cf = std::complex<float>;
constexpr double OUT_RATE = 27e6;

struct FilterSpec {
  int taps = 8;            // 8, 16, 24, 32, 48 or 64
  double cut = 1.0;        // -6 dB point over half the input rate
  double beta = 3.0;       // Kaiser. (Taps fitted to HDZero's band by least squares have a smaller error on paper and were 0.3 dB
                           // worse on a real recording; 16 taps were 0.1 dB better for 1.4 times the time.)
};

// Samples here are 16-bit whole numbers, 16384 = full scale: the chip's 12 bits times 8 (stream.h centre()), so that the mean can be
// taken off them to an eighth. As floats they were twice the memory, and everything done with them took about twice as long on the Switch.
constexpr int UNIT = 16384;

// Polyphase filter, the nearest of 256 phases (off by 1/512 sample at most: an error 54 dB down), its taps in 1/16384. State carries over calls: any cutting up of the input gives the same output. Nothing it can do
// wrong is large: all below half the input rate stays (the equalizer takes the slope at the edges out with the
// channel), and what lies above, the images, falls outside the carriers as long as the input is wider than the signal.
class RateResampler {
 public:
  explicit RateResampler(double in_rate, FilterSpec f = {});
  void set_rate(double in_rate) { step_ = in_rate / OUT_RATE; }  // at any time, without a jump
  double rate() const { return step_ * OUT_RATE; }
  // At most n * 27e6 / rate + 2 values to out. Returns how many.
  size_t process(const int16_t *re, const int16_t *im, size_t n, cf *out);
  // `lost` input samples are missing here: zeros, and the fraction by moving the filter. out as for process(lost + 1).
  size_t gap(double lost, cf *out);
  size_t room(double n) const { return size_t(n / step_) + 4; }
 private:
  template <int TAPS> size_t run(const int16_t *re, const int16_t *im, int fill, cf *out);
  size_t run(const int16_t *re, const int16_t *im, int fill, cf *out);   // all outputs re[0 .. fill) is enough for, from pos_ on
  static constexpr int PHASES = 256;
  int taps_;
  double step_, pos_;            // input samples per output; place of the next output, counted from re_[0]
  std::vector<int16_t> h_;       // per phase: the taps
  std::vector<int16_t> re_, im_;   // the last samples, which the next outputs still read: fill_ of them
  int fill_;
};

// Where symbols start, from the cyclic prefix: the place 0..1055 (with a fraction) in y's symbol period, over whole
// symbols in y[0..n). quality: 1 = a clean signal, noise about 1 / sqrt(32 x symbols). cfo_hz: the carrier within +-13 kHz.
struct Timing { double at = 0, quality = 0, cfo_hz = 0; };
// near: where it should be, +-reach; only there it is looked for, at a tenth of the cost. Negative: anywhere.
Timing symbol_timing(const cf *y, size_t n, double near = -1, int reach = 40);

// How much longer than 1056 samples y's symbols are, in parts per million. Pieces: runs of y without a gap inside
// (start, length); how far apart they are does not matter. ok: false = no HDZero signal found in it.
// Multiply the assumed input rate by (1 + ppm / 1e6) to take it out. Range +-range_ppm.
struct ClockGuess { bool ok = false; double ppm = 0, quality = 0; };
ClockGuess estimate_clock(const cf *y, const std::vector<std::pair<size_t, size_t>> &pieces, double range_ppm = 1500);

// The same from the input: resamples at `nominal`, measures, and again at the rate found. 0 = not found.
double estimate_rate(const int16_t *re, const int16_t *im, const std::vector<std::pair<size_t, size_t>> &pieces, double nominal, double *quality = nullptr);

}  // namespace rx
