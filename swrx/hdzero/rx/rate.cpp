#include "rate.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

#if defined(__aarch64__) && !defined(RX_PLAIN)
#include <arm_neon.h>
#define RX_NEON
#endif

#include "../hdz/tables.h"

namespace rx {

using hdz::CP, hdz::N, hdz::T;

constexpr int ONE = 16384, BITS = 28;   // a tap of 1; the bits after the point of a sum of taps times samples: UNIT x ONE = 1
static_assert(int64_t(UNIT) * ONE == 1 << BITS);

static double i0(double x) {
  double s = 1, t = 1;
  for (int k = 1; k < 40; k++) t *= (x / (2 * k)) * (x / (2 * k)), s += t;
  return s;
}

RateResampler::RateResampler(double in_rate, FilterSpec f) : taps_(f.taps), h_(size_t(PHASES + 1) * size_t(f.taps)), re_(size_t(f.taps) * 4), im_(size_t(f.taps) * 4), fill_(f.taps / 2) {
  if (taps_ != 8 && taps_ != 16 && taps_ != 24 && taps_ != 32 && taps_ != 48 && taps_ != 64) throw std::invalid_argument("taps");
  set_rate(in_rate);
  pos_ = taps_ / 2;  // the first input; before it zeros
  const auto tap = [&](double t) {  // t input samples from the middle
    const double r = t / (taps_ / 2.0), x = std::numbers::pi * f.cut * t;
    return std::abs(r) >= 1 ? 0.0 : f.cut * (std::abs(x) < 1e-9 ? 1.0 : std::sin(x) / x) * i0(f.beta * std::sqrt(1 - r * r)) / i0(f.beta);
  };
  std::vector<double> a(static_cast<size_t>(taps_));
  for (int p = 0; p <= PHASES; p++) {
    double s = 0;
    for (int k = 0; k < taps_; k++) s += a[size_t(k)] = tap(k - (taps_ / 2 - 1) - double(p) / PHASES);
    int16_t *const h = &h_[size_t(p * taps_)];
    int sum = 0;
    for (int k = 0; k < taps_; k++) sum += h[k] = int16_t(std::lround(a[size_t(k)] / s * ONE));
    *std::max_element(h, h + taps_) += int16_t(ONE - sum);   // every phase exactly the same at 0 Hz
  }
}

template <int TAPS> size_t RateResampler::run(const int16_t *re, const int16_t *im, int fill, cf *out) {
  // the place in 1/2^32 samples: whole part and phase without a conversion
  const uint64_t step = uint64_t(std::llround(step_ * 4294967296.0)), from = uint64_t(std::llround(pos_ * 4294967296.0));
  const uint64_t end = uint64_t(std::max(0, fill - TAPS / 2)) << 32;
  const int16_t *const H = h_.data(), *const R = re - TAPS / 2 + 1, *const I = im - TAPS / 2 + 1;
  uint64_t p = from;
  float *o = reinterpret_cast<float *>(out);
#ifdef RX_NEON
  // four outputs at a time: their sums are added up together
  for (; p + 3 * step < end; o += 8) {
    int32x4_t r[4], q[4];
    for (int j = 0; j < 4; j++, p += step) {
      const size_t i = size_t(p >> 32);
      const int16_t *const h = H + (((p & 0xFFFFFFFF) + (1u << 23)) >> 24) * TAPS, *const xr = R + i, *const xi = I + i;
      int16x8_t c = vld1q_s16(h), a = vld1q_s16(xr), b = vld1q_s16(xi);
      r[j] = vmlal_high_s16(vmull_s16(vget_low_s16(a), vget_low_s16(c)), a, c), q[j] = vmlal_high_s16(vmull_s16(vget_low_s16(b), vget_low_s16(c)), b, c);
      for (int k = 8; k < TAPS; k += 8) {
        c = vld1q_s16(h + k), a = vld1q_s16(xr + k), b = vld1q_s16(xi + k);
        r[j] = vmlal_high_s16(vmlal_s16(r[j], vget_low_s16(a), vget_low_s16(c)), a, c), q[j] = vmlal_high_s16(vmlal_s16(q[j], vget_low_s16(b), vget_low_s16(c)), b, c);
      }
    }
    const float32x4_t x = vcvtq_n_f32_s32(vpaddq_s32(vpaddq_s32(r[0], r[1]), vpaddq_s32(r[2], r[3])), BITS);
    const float32x4_t y = vcvtq_n_f32_s32(vpaddq_s32(vpaddq_s32(q[0], q[1]), vpaddq_s32(q[2], q[3])), BITS);
    vst1q_f32(o, vzip1q_f32(x, y)), vst1q_f32(o + 4, vzip2q_f32(x, y));
  }
#endif
  for (; p < end; p += step, o += 2) {
    const size_t i = size_t(p >> 32);
    const int16_t *const h = H + (((p & 0xFFFFFFFF) + (1u << 23)) >> 24) * TAPS, *const xr = R + i, *const xi = I + i;
    int32_t r = 0, q = 0;
    for (int k = 0; k < TAPS; k++) r += h[k] * xr[k], q += h[k] * xi[k];
    o[0] = float(r) * (1.0f / (1 << BITS)), o[1] = float(q) * (1.0f / (1 << BITS));
  }
  const size_t n = size_t(o - reinterpret_cast<float *>(out)) / 2;
  pos_ += double(n) * step_;
  return n;
}

size_t RateResampler::run(const int16_t *re, const int16_t *im, int fill, cf *out) {
  return taps_ == 8 ? run<8>(re, im, fill, out) : taps_ == 16 ? run<16>(re, im, fill, out) : taps_ == 24 ? run<24>(re, im, fill, out) : taps_ == 32 ? run<32>(re, im, fill, out) : taps_ == 48 ? run<48>(re, im, fill, out) : run<64>(re, im, fill, out);
}

// The first few behind those kept, for the outputs that need both; the rest is read where it lies
size_t RateResampler::process(const int16_t *re, const int16_t *im, size_t n, cf *out) {
  const int kept = fill_, m = int(std::min(n, size_t(2 * taps_)));
  std::copy(re, re + m, re_.begin() + fill_), std::copy(im, im + m, im_.begin() + fill_);
  fill_ += m;
  size_t got = run(re_.data(), im_.data(), fill_, out);
  const bool more = n > size_t(m);
  if (more) pos_ -= kept, fill_ = int(n), got += run(re, im, fill_, out + got);
  // keep what the next output still reads, and one more: gap() may step back half a sample
  const int drop = std::max(0, std::min(fill_, int(pos_) - taps_ / 2));
  if (more) std::copy(re + drop, re + fill_, re_.begin()), std::copy(im + drop, im + fill_, im_.begin());
  else if (drop) std::copy(re_.begin() + drop, re_.begin() + fill_, re_.begin()), std::copy(im_.begin() + drop, im_.begin() + fill_, im_.begin());
  fill_ -= drop, pos_ -= drop;
  return got;
}

size_t RateResampler::gap(double lost, cf *out) {
  // one step of the converter up or down instead of zeros: a run of zeros can look like a header (hdz/frontend.h placeholders)
  static const std::vector<int16_t> zero = [] { std::vector<int16_t> z(1024); uint32_t s = 1; for (int16_t &v : z) s = s * 1664525u + 1013904223u, v = s >> 31 ? UNIT / 2048 : -UNIT / 2048; return z; }();
  const int64_t n = std::max<int64_t>(0, std::llround(lost));
  size_t got = 0;
  for (int64_t k = n; k > 0; k -= 1024) got += process(zero.data(), zero.data(), size_t(std::min<int64_t>(k, 1024)), out + got);
  pos_ -= std::clamp(lost - double(n), -0.5, 0.5);  // the samples after it are this much later than n zeros make them
  return got;
}

// sum over the symbols in y of y[i + N] conj(y[i]) per place in the period, then over the prefix's 32 places
namespace {
struct Corr { std::vector<std::complex<double>> w; double power = 0; int syms = 0; };
// The same at the places from .. from + places - 1 (round the period) only: the rest stays 0, the power is taken from there
Corr cp_near(const cf *y, size_t n, int from, int places) {
  Corr c;
  const int m = places + CP;
  c.syms = int(n / size_t(T));
  std::vector<float> re(size_t(m), 0.0f), im(size_t(m), 0.0f), pw(size_t(m), 0.0f);
  from = (from % T + T) % T;
  for (int s = 0; s < c.syms; s++) {
    const float *__restrict b = reinterpret_cast<const float *>(y + s * T + from), *__restrict a = b + 2 * N;
    float *__restrict r = re.data(), *__restrict q = im.data(), *__restrict p = pw.data();
    if (size_t(s * T + from + m + N) > n) { c.syms = s; break; }
    for (int i = 0; i < m; i++) {
      const float ar = a[2 * i], ai = a[2 * i + 1], br = b[2 * i], bi = b[2 * i + 1];
      r[i] += ar * br + ai * bi, q[i] += ai * br - ar * bi, p[i] += br * br + bi * bi;
    }
  }
  for (int i = 0; i < m; i++) c.power += pw[size_t(i)];
  c.power *= double(CP) / m;
  c.w.resize(T);
  for (int i = 0; i < places; i++) {
    std::complex<double> w = 0;
    for (int k = 0; k < CP; k++) w += std::complex<double>(re[size_t(i + k)], im[size_t(i + k)]);
    c.w[size_t((from + i) % T)] = w;
  }
  return c;
}
Corr cp_corr(const cf *y, size_t n, double period) {
  Corr c;
  const int lag = int(std::lround(period * N / T));
  c.syms = n < size_t(T + lag) ? 0 : int(double(n - size_t(lag + T)) / period) + 1;
  std::vector<double> re(T), im(T);
  for (int s = 0; s < c.syms; s++) {
    const cf *p = y + std::llround(s * period);
    for (int i = 0; i < T; i++) {
      const float ar = p[i + lag].real(), ai = p[i + lag].imag(), br = p[i].real(), bi = p[i].imag();
      re[size_t(i)] += ar * br + ai * bi, im[size_t(i)] += ai * br - ar * bi, c.power += br * br + bi * bi;
    }
  }
  c.power *= double(CP) / T;
  c.w.resize(T);
  std::complex<double> w = 0;
  for (int i = 0; i < CP; i++) w += std::complex<double>(re[size_t(i)], im[size_t(i)]);
  for (int i = 0; i < T; i++) {
    c.w[size_t(i)] = w;
    const size_t a = size_t((i + CP) % T);
    w += std::complex<double>(re[a] - re[size_t(i)], im[a] - im[size_t(i)]);
  }
  return c;
}
// the triangle's top from its two flanks, D samples either side
Timing peak(const Corr &c) {
  Timing t;
  if (!c.syms) return t;
  size_t best = 0;
  for (size_t i = 1; i < T; i++) if (std::norm(c.w[i]) > std::norm(c.w[best])) best = i;
  const std::complex<double> u = std::conj(c.w[best]) / (std::abs(c.w[best]) + 1e-30);
  double num = 0, top = std::abs(c.w[best]);
  const auto at = [&](long i) { return (c.w[size_t(((long(best) + i) % T + T) % T)] * u).real(); };
  for (int d = 6; d <= 14; d++) num += at(d) - at(-d);
  t.at = double(best) + std::clamp(num / 9 / (2 * top / CP), -8.0, 8.0);
  t.quality = top / (c.power + 1e-30);
  t.cfo_hz = std::arg(c.w[best]) / (2 * std::numbers::pi) * OUT_RATE / N;
  return t;
}
}  // namespace

Timing symbol_timing(const cf *y, size_t n, double near, int reach) {
  // 14 places either side of the top are its flanks
  if (near >= 0) {
    Timing t = peak(cp_near(y, n, int(std::lround(near)) - reach - 14, 2 * (reach + 14) + 1));
    t.at -= T * std::floor(t.at / T);
    // (on the edge of where it was looked for the flanks are missing. Not found: the caller says so, and looks anywhere
    // next time. Looking anywhere at once made a weak signal cost the most.)
    const double off = t.at - near - T * std::round((t.at - near) / T);
    if (std::abs(off) > reach) t.quality = 0;
    return t;
  }
  Timing t = peak(cp_corr(y, n, T));
  if (t.at < 0) t.at += T;
  if (t.at >= T) t.at -= T;
  return t;
}

ClockGuess estimate_clock(const cf *y, const std::vector<std::pair<size_t, size_t>> &pieces, double range) {
  ClockGuess g;
  // coarse: the period at which the prefixes of each piece fall on one place. 24 symbols at a time are enough to tell
  // 200 ppm, so a long piece is cut: their peaks are added without regard to where they are
  double best = -1, all = 0, coarse = 0;
  std::vector<std::pair<size_t, size_t>> part;
  for (auto [a, n] : pieces)
    for (size_t o = 0; o + size_t(12 * T + N) <= n; o += size_t(48 * T)) part.push_back({a + o, std::min(n - o, size_t(48 * T + N))});
  if (part.size() > 6) part.resize(6);
  if (part.empty()) return g;
  for (double e = -range; e <= range + 1; e += 100) {
    double s = 0, p = 0;
    for (auto [a, n] : part) {
      const Corr c = cp_corr(y + a, n, T * (1 + e * 1e-6));
      double m = 0;
      for (const auto &w : c.w) m = std::max(m, std::abs(w));
      s += m, p += c.power;
    }
    if (s > best) best = s, all = p, coarse = e;
  }
  g.quality = best / (all + 1e-30);
  if (g.quality < 0.4) return g;
  // fine: where the prefix is in every group of symbols against where the coarse period puts it; one line's
  // slope through all pieces, each with its own start
  const double per = T * (1 + coarse * 1e-6);
  double sxx = 0, sxy = 0;
  for (auto [a, n] : pieces) {
    std::vector<double> x, v;
    // (between gaps a millisecond apart there are no two groups of 16: at least three, of 4 symbols if need be)
    const int G = n < size_t(N) ? 16 : std::clamp(int(double(n - N) / per / 3.2), 4, 16);
    for (int k = 0;; k++) {
      const double o = k * G * per;
      if (o + G * per + N + 2 > double(n)) break;
      const Timing t = peak(cp_corr(y + a + std::llround(o), size_t(G * per) + N, per));
      if (t.quality < 0.35) continue;
      double d = t.at + double(std::llround(o)) - o;
      if (!v.empty()) d -= T * std::round((d - v.back()) / T);
      if (!v.empty() && std::abs(d - v.back()) > 12) continue;
      x.push_back(o / T), v.push_back(d);
    }
    double mx = 0, mv = 0;
    for (size_t i = 0; i < x.size(); i++) mx += x[i] / double(x.size()), mv += v[i] / double(x.size());
    for (size_t i = 0; i < x.size(); i++) sxx += (x[i] - mx) * (x[i] - mx), sxy += (x[i] - mx) * (v[i] - mv);
  }
  if (sxx <= 0) return g;
  g.ok = true, g.ppm = coarse + sxy / sxx / T * 1e6;
  return g;
}

double estimate_rate(const int16_t *re, const int16_t *im, const std::vector<std::pair<size_t, size_t>> &pieces, double nominal, double *quality) {
  double rate = nominal;
  for (int round = 0; round < 3; round++) {
    std::vector<cf> y;
    std::vector<std::pair<size_t, size_t>> p;
    for (auto [a, n] : pieces) {
      RateResampler rs(rate);
      const size_t at = y.size();
      y.resize(at + rs.room(double(n)));
      const size_t got = rs.process(re + a, im + a, n, y.data() + at);
      y.resize(at + got);
      if (got > 64) p.push_back({at + 32, got - 32});
    }
    const ClockGuess g = estimate_clock(y.data(), p, round ? 300 : 1500);
    if (quality) *quality = g.quality;
    if (!g.ok) return 0;
    rate *= 1 + g.ppm * 1e-6;
    if (std::abs(g.ppm) < 2) break;
  }
  return rate;
}

}  // namespace rx
