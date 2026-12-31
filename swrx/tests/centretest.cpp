// The eight-lane restore_centre() against the plain loop, on an FM signal through the same high-pass, and how long each takes.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include "../src/stitch.h"
void restore_centre(std::vector<cf> &x, double fs);
int main() {
  std::mt19937 g(1); std::normal_distribution<float> no(0, 25); const double fs = 20.2; std::vector<cf> x(15000); double ph = 0; float mr = 0, mi = 0; const float p = float(2 * M_PI * .52 / fs);
  for (size_t i = 0; i < x.size(); i++) { ph += 2 * M_PI * (1.5 * std::sin(i * .005) + .8 * std::sin(i * .07)) / fs; const float r = 1500 * std::cos(ph) + no(g), q = 1500 * std::sin(ph) + no(g); const float a = r - mr, b = q - mi; mr += p * a; mi += p * b; x[i] = cf(a, b); }
  auto y = x; restore_centre(y, fs); std::vector<cf> z = x; { std::vector<float> a(z.size() / 8); for (size_t i = 0; i < a.size(); i++) a[i] = std::norm(z[i * 8]); auto q = a.begin() + a.size() * 6 / 10; std::nth_element(a.begin(), q, a.end()); const float R = std::sqrt(*q), k = float(.05 * 40 / fs); float m = 0, n = 0;
    for (auto &v : z) { const float yr = v.real(), yi = v.imag(), r = yr + m + .5f * p * yr, i = yi + n + .5f * p * yi, e = std::sqrt(r * r + i * i) + 1e-3f, c = k * std::clamp((R - e) / e, -1.f, 1.f); v = cf(r, i); m += p * yr + c * r; n += p * yi + c * i; } }
  double e = 0, w = 0; for (size_t i = 0; i < x.size(); i++) { const double d = std::abs(std::arg(y[i] * std::conj(z[i]))); e += d * d; w = std::max(w, d); } printf("phase difference rms %.5f rad, most %.5f\n", std::sqrt(e / x.size()), w);
  const auto t = std::chrono::steady_clock::now(); for (int i = 0; i < 200; i++) { y = x; restore_centre(y, fs); } printf("%.0f us each\n", std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t).count() / 200);
}
