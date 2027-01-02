// swrx's own, not fpvDROID's: the samples missing inside a symbol (FrontEnd::hole), worked out from the symbol's own cells.
//
// The Switch's recorder restarts 650 times a second, mostly twice 384 samples apart, and each time leaves some 70 to 90 of a
// symbol's 1024 samples empty. Every carrier then has a piece of all the others in it, at -11 dB for one hole and -8 dB for
// two, and a third of the cells are wrong. Besides, how long the recorder was away is known to +-2 samples only (MEASURED:
// 31 to 42 samples and more, any fraction), and by that the samples after a hole are out of place against those before it.
//
// But the symbol is the sum of its carriers, and what those carry can be guessed: its pilots are known, which tells each
// piece's place; the cells are decided softly (one between two points counts as between them); what all of them add up to
// is held against the samples that did come, each piece at its place, and what is left over corrects the cells. A few rounds.
#pragma once
#include <complex>
#include <cstdint>

#include "channel.h"

namespace hdz {

struct HoleSpan {
  int16_t from = 0, to = 0;  // samples of the FFT's window that did not come, from `from` up to `to`
};

// A symbol with holes as the sync side has it: the samples of the FFT's window (samples.h), to be turned by
// exp(i (phase + step n)) as the carrier is taken out; and the turn exp(i (a + b j)) that carrier j (from -444 on) is to get
// after the FFT, by the symbols before it. placed: those end right before this one, so its first piece is in place.
struct HoleSymbol {
  static constexpr int MOST = 3;  // holes
  int8_t n = 0;                   // how many it has (over MOST: more than that)
  bool placed = false;
  HoleSpan at[MOST];
  double phase = 0, step = 0, a = 0, b = 0;
  union { uint16_t re[N]; };
  union { uint16_t im[N]; };
  HoleSymbol() {}
};

// ph: its pilot phase; g: what makes cells of carriers; noise: the constellation error of symbols without a hole. The band
// (kBand carriers) as it would have come whole goes to `out`. False: not done, nothing was found in it.
bool fill_holes(const HoleSymbol &s, int ph, const Gains &g, float noise, std::complex<float> *out);

}  // namespace hdz
