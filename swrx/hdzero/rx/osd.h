// The flight controller's OSD (its MSP DisplayPort characters, which the transmitter sends beside the picture: hdz/datalink.h), drawn into
// the picture, so that it is wherever the picture goes: the window, the page, a clip.
//
// Laid out as the HDZero goggles do (hdzero-goggle src/core/osd.c) and fpvDROID after them (native/radio/osd_draw.h): 50 x 18 characters
// at (20, 40) of a 1280 x 720 screen, 24 x 36 each; any other grid (53 x 20) in the middle. That screen is as tall as the picture and wider,
// so it is squeezed to the picture's width: 18 x 36 on 960 x 720. Shown at 16:9 the characters have their own shape again.
//
// The font is the goggles': 16 x 32 characters of 24 x 36, the second 256 its second page, grey 7f7f7f is see-through. It is scaled once,
// by area, when a picture's size is first seen: leaving out columns gave strokes of uneven width.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "../hdz/datalink.h"

namespace rx {

class OsdPainter {
 public:
  static constexpr int GW = 24, GH = 36, ACROSS = 16, GLYPHS = 512;
  bool load(const std::string &bmp);               // 24 bits a pixel, not packed, 384 x 1152 at least. False: no such font, and draw() does nothing
  bool ready() const { return !font_.empty(); }
  void draw(const hdz::Osd &o, uint8_t *rgbx, int w, int h);   // the picture must be the caller's alone meanwhile. One thread
 private:
  const uint32_t *glyph(int g);
  std::vector<uint32_t> font_;                     // GLYPHS x GH x GW: 0 see-through, else 0xff000000 | B << 16 | G << 8 | R
  int w_ = 0, h_ = 0, gw_ = 0, gh_ = 0;            // the picture's size that scaled_ is for, and a character's in it
  std::vector<uint32_t> scaled_;                   // colour times cover, and the cover on top
  std::vector<uint8_t> have_;
};

}  // namespace rx
