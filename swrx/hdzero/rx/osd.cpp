#include "osd.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

namespace rx {

bool OsdPainter::load(const std::string &path) {
  font_.clear(), w_ = 0;
  std::ifstream f(path, std::ios::binary);
  const std::vector<char> b{std::istreambuf_iterator<char>(f), {}};
  const auto r32 = [&](size_t at) { uint32_t v; std::memcpy(&v, &b[at], 4); return v; };
  if (b.size() < 54 || b[0] != 'B' || b[1] != 'M' || (r32(28) & 0xFFFF) != 24 || r32(30)) return false;
  const int64_t at = r32(10), w = int32_t(r32(18)), hh = int32_t(r32(22)), h = std::abs(hh), line = (3 * w + 3) & ~3;   // (a height above 0: the last line first)
  if (w < ACROSS * GW || h < GLYPHS / ACROSS * GH || w > 8192 || h > 8192 || at + line * h > int64_t(b.size())) return false;
  font_.resize(size_t(GLYPHS) * GH * GW);
  for (int g = 0; g < GLYPHS; g++)
    for (int y = 0; y < GH; y++)
      for (int x = 0; x < GW; x++) {
        const int64_t v = g / ACROSS * GH + y;
        const auto *p = reinterpret_cast<const uint8_t *>(&b[size_t(at + line * (hh > 0 ? h - 1 - v : v) + 3 * (g % ACROSS * GW + x))]);
        if (p[0] != 0x7f || p[1] != 0x7f || p[2] != 0x7f) font_[(size_t(g) * GH + size_t(y)) * GW + size_t(x)] = 0xff000000u | uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2];
      }
  return true;
}

// Each pixel the mean of what it covers of the font's
const uint32_t *OsdPainter::glyph(int g) {
  uint32_t *const out = &scaled_[size_t(g) * size_t(gw_) * size_t(gh_)];
  if (have_[size_t(g)]) return out;
  have_[size_t(g)] = 1;
  const uint32_t *const in = &font_[size_t(g) * GH * GW];
  const double sx = 1280.0 / w_, sy = 720.0 / h_;
  for (int y = 0; y < gh_; y++)
    for (int x = 0; x < gw_; x++) {
      const double x0 = x * sx, x1 = std::min<double>(GW, x0 + sx), y0 = y * sy, y1 = std::min<double>(GH, y0 + sy);
      double sum[4] = {};
      for (int v = int(y0); v < y1; v++)
        for (int u = int(x0); u < x1; u++) {
          const double part = (std::min<double>(u + 1, x1) - std::max<double>(u, x0)) * (std::min<double>(v + 1, y1) - std::max<double>(v, y0));
          const uint32_t p = in[v * GW + u];
          for (int c = 0; c < 4; c++) sum[c] += part * (p >> (8 * c) & 255);
        }
      uint32_t p = 0;
      for (int c = 0; c < 4; c++) p |= uint32_t(std::clamp(int(std::lround(sum[c] / (sx * sy))), 0, 255)) << (8 * c);
      out[y * gw_ + x] = p;
    }
  return out;
}

void OsdPainter::draw(const hdz::Osd &o, uint8_t *rgbx, int w, int h) {
  if (font_.empty() || o.cols <= 0 || o.rows <= 0 || w <= 0 || h <= 0) return;
  if (w != w_ || h != h_) {
    w_ = w, h_ = h, gw_ = (GW * w + 1279) / 1280, gh_ = (GH * h + 719) / 720;
    scaled_.assign(size_t(GLYPHS) * size_t(gw_) * size_t(gh_), 0), have_.assign(GLYPHS, 0);
  }
  const int cols = std::min(o.cols, int(hdz::Osd::COLS)), rows = std::min(o.rows, int(hdz::Osd::ROWS));
  const int ox = o.cols == 50 ? 20 : 640 - o.cols * GW / 2, oy = o.rows == 18 ? 40 : 360 - o.rows * GH / 2;
  const auto px = [&](int c) { return (ox + c * GW) * w / 1280; };
  const auto py = [&](int r) { return (oy + r * GH) * h / 720; };
  for (int r = 0; r < rows; r++)
    for (int c = 0; c < cols; c++) {
      const int v = o.cell[r][c] & (GLYPHS - 1), x = px(c), y = py(r);
      if (!v || v == ' ' || x < 0 || y < 0) continue;
      const int n = std::min({px(c + 1) - x, gw_, w - x}), m = std::min({py(r + 1) - y, gh_, h - y});
      const uint32_t *const g = glyph(v);
      for (int j = 0; j < m; j++) {
        const auto *__restrict s = reinterpret_cast<const uint8_t *>(g + j * gw_);
        uint8_t *__restrict d = rgbx + (size_t(y + j) * size_t(w) + size_t(x)) * 4;
        for (int i = 0; i < n; i++)
          for (int k = 0; k < 4; k++) { const unsigned u = d[4 * i + k] * (255u - s[4 * i + 3]) + 128; d[4 * i + k] = uint8_t(s[4 * i + k] + ((u + (u >> 8)) >> 8)); }   // (/ 255, rounded)
      }
    }
}

}  // namespace rx
