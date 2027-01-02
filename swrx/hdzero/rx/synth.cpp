#include "synth.h"

#include <algorithm>
#include <cmath>
#include <bit>
#include <numbers>

#include "../hdz/channel.h"
#include "../hdz/fft.h"
#include "../hdz/hdz.h"
#include "../hdz/sequences.h"
#include "../hdz/tables.h"

namespace rx {

using namespace hdz;

namespace {
constexpr int FRAME = k720p60.frame;
constexpr size_t STREAM = k720p60.stream();
constexpr float AXIS = 1.1547f;   // the size of a header's points: sqrt(4 / 3)
constexpr double PI = std::numbers::pi;
double bessel(double x) { double s = 1, t = 1; for (int k = 1; k < 40; k++) t *= (x / (2 * k)) * (x / (2 * k)), s += t; return s; }

cf point(int v) { return {(v & 4 ? 0.894427f : 0.447214f) * (v & 1 ? 1.f : -1.f), (v & 8 ? 0.894427f : 0.447214f) * (v & 2 ? 1.f : -1.f)}; }

// y at 27 MS/s read anywhere: 64 taps, 2048 phases, over 90 dB for +-11.8 MHz
struct Reader {
  static constexpr int TAPS = 64, PH = 2048;
  std::vector<float> h;
  Reader() : h(size_t(PH + 1) * TAPS) {
    for (int p = 0; p <= PH; p++)
      for (int k = 0; k < TAPS; k++) {
        const double t = k - (TAPS / 2 - 1) - double(p) / PH, r = t / (TAPS / 2);
        h[size_t(p * TAPS + k)] = float(std::abs(r) >= 1 ? 0 : (std::abs(t) < 1e-9 ? 1 : std::sin(PI * t) / (PI * t)) * bessel(9 * std::sqrt(1 - r * r)) / bessel(9));
      }
  }
  cf at(const std::vector<cf> &y, double t) const {
    const long i = long(std::floor(t));
    if (i < TAPS || i + TAPS >= long(y.size())) return 0;
    const double f = (t - double(i)) * PH;
    const int p = int(f);
    const float m = float(f - p), *a = &h[size_t(p * TAPS)], *b = a + TAPS;
    const cf *x = &y[size_t(i - TAPS / 2 + 1)];
    float re = 0, im = 0;
    for (int k = 0; k < TAPS; k++) { const float c = a[k] + m * (b[k] - a[k]); re += c * x[k].real(), im += c * x[k].imag(); }
    return {re, im};
  }
};

// The data link, hdz/datalink.cpp backwards (after fpvDROID's tools/hdz_tx.h): the status packet and a packet a line, over and over, 15 bytes to
// a block of 128 bits, permuted, XORed with the idle block, then the convolutional code, whose two outputs are a cell's two signs
class Link {
 public:
  explicit Link(const std::vector<std::string> &screen) {
    const uint8_t status[15] = {0x99, 'B', 'T', 'F', 'L', 0, 0x80, 0, 0, 0x55, 3, 0xAA, 1, 5, 0};   // (as a real one in 720p60 says)
    packet(0xFF, {status, status + 15});
    for (size_t r = 0; r < screen.size() && r < 18; r++) {
      std::vector<uint8_t> d(7);
      for (size_t c = 0; c < screen[r].size() && c < 50; c++) if (screen[r][c] != ' ') d[c >> 3] |= uint8_t(1 << (c & 7)), d.push_back(uint8_t(screen[r][c]));
      d.resize(d.size() + (d.size() - 7 + 7) / 8);   // (the font's second page: none of them)
      packet(uint8_t(1 << 5 | r), d);
    }
    bytes_.resize((bytes_.size() + 119) / 120 * 120);
  }
  cf next() {
    if (at_ == 128) block(), at_ = 0;
    coder_ = (coder_ << 1 | bits_[at_++]) & 0x7f;
    const auto out = [&](unsigned taps) { return std::popcount(coder_ & taps) & 1 ? .7071f : -.7071f; };
    return {out(0b1001111), out(0b1101101)};
  }
 private:
  void packet(uint8_t type, const std::vector<uint8_t> &d) {
    std::vector<uint8_t> p = {0x56, 0x80, type, uint8_t(d.size())};
    p.insert(p.end(), d.begin(), d.end());
    uint8_t sum = 0, crc = 0;
    for (const uint8_t b : p) { sum ^= b, crc ^= b; for (int k = 0; k < 8; k++) crc = uint8_t(crc & 0x80 ? crc << 1 ^ 0xD5 : crc << 1); }
    p.push_back(sum), p.push_back(crc);
    bytes_.insert(bytes_.end(), p.begin(), p.end());
  }
  void block() {
    const uint8_t *const b = &bytes_[15 * (n_ % (bytes_.size() / 15))], *const idle = DL_IDLE[n_ % 8];
    n_++;
    for (int i = 0; i < 8; i++) bits_[i] = (idle[0] | 0xC0) >> (7 - i) & 1;
    for (int i = 0; i < 120; i++) { const int o = DL_PERM[i]; bits_[8 + o] = (b[i / 8] >> (7 - i % 8) & 1) ^ (idle[1 + o / 8] >> (7 - o % 8) & 1); }
  }
  std::vector<uint8_t> bytes_;
  uint8_t bits_[128] = {};
  size_t n_ = 0;
  int at_ = 128;
  unsigned coder_ = 0;
};
}  // namespace

Synth make_synth(const SynthSpec &s) {
  Synth o;
  std::mt19937 g(s.seed);
  std::normal_distribution<float> gauss;
  const auto bits = [&] { return int(g() >> 28); };
  // the symbols, at 27 MS/s with carrier K on K x 26.367 kHz
  // (as a real transmitter: every pilot has its own sign, the header is two known symbols, symbols 0, 1, 23 and a long frame's
  // last bring no cells and the last cells come with the next frame's symbol 2. hdz/channel.h, hdz/sequences.h, hdz/mode.h)
  bool pilot[N] = {};
  for (const int k : PILOTS) pilot[k + 513] = true;
  const float scale = 1 / std::sqrt(889.0f);
  int total = s.lead + 40;
  for (int f = 0; f < s.frames; f++) total += FRAME + (f % 7 == 6);
  std::vector<cf> y(200, 0);
  y.reserve(size_t(total) * T + 400);
  int frame = -1, left = s.lead, sym = 0;   // sym: of this frame
  size_t at = 0;                            // cells of its picture sent
  const unsigned start_phase = g() & 3;
  Link link(s.osd);
  for (int n = 0; n < total; n++) {
    if (!left) {
      frame++, sym = 0;
      left = frame < s.frames ? FRAME + (frame % 7 == 6) : 1 << 30;
      if (frame < s.frames) {
        o.cells.emplace_back(STREAM), o.carrier.emplace_back(STREAM);
        for (auto &c : o.cells.back()) c = uint8_t(bits());
      }
    }
    const int ph = int((start_phase - unsigned(n)) & 3);
    const bool inside = frame >= 0 && frame < s.frames, after = frame == s.frames && sym < TAIL_END;
    cf X[N] = {};   // by carrier, modulo N
    const int of = sym <= TAIL_END ? frame - 1 : frame;   // whose cells this symbol brings
    const bool cells = of >= 0 && of < s.frames && (sym == TAIL_END || (sym >= 19 && sym < FRAME && sym != 23));
    if (sym == 19) at = 0;
    for (int j = N - 1; j >= 0; j--) {
      const int k = j - 513;
      if (std::abs(k) > 444) continue;
      cf v = (inside || after) && !cells ? cf(AXIS * (sym == 3 ? kSync : kFill)[size_t(k + 444)]) : point(bits());
      if (k >= -8 && k <= 3) v = 0;
      else if (k >= -11 && k <= 11) v = {g() & 1 ? .7071f : -.7071f, g() & 1 ? .7071f : -.7071f};
      if (!s.osd.empty() && k >= -11 && k <= -9) v = link.next();
      if (cells && DATA_CELL[ph][j] && at < STREAM) {
        const int fi = XOR_PATTERN[ph][j] >> 2, fq = XOR_PATTERN[ph][j] & 3;
        const int x = (fi >= 2) | (fq >= 2) << 1 | (fi == 0 || fi == 3) << 2 | (fq == 0 || fq == 3) << 3;
        o.carrier[size_t(of)][at] = int16_t(k);
        v = point(o.cells[size_t(of)][at++] ^ x);
      }
      if (((k % 8) + 8) % 8 == 4 && !(k >= -8 && k <= 3) && ((k + 444) / 8) % 4 == ph) v = kPilotSize * kPilotSign[size_t(k + 444)];
      if (pilot[j]) v = kPilotSize * kPilotSign[size_t(k + 444)];
      X[(k + N) % N] = v * scale;
    }
    for (cf &v : X) v = std::conj(v);
    fft1024(X);
    for (int i = -CP; i < N; i++) y.push_back(std::conj(X[(i + N) % N]));
    left--, sym++;
  }
  y.resize(y.size() + 200);
  // as the recorder takes it
  static const Reader rd;
  o.true_rate = s.rate * (1 + s.ppm * 1e-6);
  const double in = OUT_RATE / o.true_rate;
  std::vector<cf> x;
  const float sigma = s.snr_db >= 200 ? 0 : float(std::sqrt(0.5 * std::pow(10, -s.snr_db / 10) * o.true_rate / 23.44e6));
  const double end = double(y.size()) - 100;
  double t = 100.37;
  double pair = 1e300, stall = s.stall_every > 0 ? s.stall_every : 1e300;
  for (double next = s.gap_every > 0 ? s.gap_every : 1e300; t < end; t += in) {
    const double n = double(x.size());
    if (n >= next || n >= pair || n >= stall) {
      const bool rest = n < next && n < pair;
      if (rest) stall += s.stall_every;
      else if (n >= pair) pair = 1e300;
      else { if (s.pair > 0) pair = next + s.pair; next += s.gap_every; }
      const double r = (double(g()) / 4294967296.0 - 0.5) * 2, us = rest ? s.stall_us + r : s.gap_us + s.gap_jitter_us * r, lost = us * o.true_rate / 1e6;
      o.gaps.push_back({x.size(), rest ? s.stall_us * o.true_rate / 1e6 : s.gap_told_us >= 0 ? s.gap_told_us * o.true_rate / 1e6 : lost, 0, rest ? 10.f : 1.f}), o.lost.push_back(lost);
      t += lost * in;
    }
    cf v = rd.at(y, t);
    if (s.echo > 0) v += float(s.echo) * rd.at(y, t - 8.1) * cf(0.6f, 0.8f);
    const double a = 2 * PI * std::fmod(s.carrier_hz / OUT_RATE * t, 1.0);
    x.push_back(v * cf(float(std::cos(a)), float(std::sin(a))) + sigma * cf(gauss(g), gauss(g)));
  }
  if (s.droop_db > 0) {  // linear phase, 33 taps, dB growing with the square beyond 7 MHz
    constexpr int L = 16;
    float h[2 * L + 1];
    for (int k = -L; k <= L; k++) {
      double v = 0;
      for (int i = 0; i < 400; i++) {
        const double f = (i + 0.5) / 800, mhz = f * o.true_rate / 1e6, d = std::max(0.0, (mhz - 7) / 4.72);
        v += std::pow(10, -s.droop_db * d * d / 20) * std::cos(2 * PI * f * k) / 400;
      }
      h[k + L] = float(v * (0.54 + 0.46 * std::cos(PI * k / (L + 1))));
    }
    std::vector<cf> z(x.size());
    for (size_t i = L; i + L < x.size(); i++) { cf v = 0; for (int k = -L; k <= L; k++) v += x[i + size_t(k)] * h[k + L]; z[i] = v; }
    x.swap(z);
  }
  x.resize(x.size() / FRAME_SAMPLES * FRAME_SAMPLES);
  o.data.assign(x.size() / FRAME_SAMPLES * FRAME_BYTES, 0xAA);
  double pw = 0;
  for (const cf &v : x) pw += std::norm(v);
  const float k = float(s.level / std::sqrt(pw / double(x.size()) / 2) / std::sqrt(2.0));
  for (size_t i = 0; i < x.size(); i++) {
    int16_t w[2] = {int16_t(std::clamp(std::lround(x[i].real() * k), -2048l, 2047l)), int16_t(std::clamp(std::lround(x[i].imag() * k), -2048l, 2047l))};
    if (s.damage && i % FRAME_SAMPLES == 0) w[1] = int16_t(w[1] & 0xF0FF);
    std::memcpy(&o.data[i / FRAME_SAMPLES * FRAME_BYTES + i % FRAME_SAMPLES * 4], w, 4);
  }
  return o;
}

}  // namespace rx
