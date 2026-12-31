// Only about a third of the picture's rows arrive in each field. Shown as they are, a moving picture falls apart into stripes of different
// age. So: each new stripe is compared with the older rows around it, the camera's motion (shift, and how it changes across the picture)
// is fitted to the last tenth of a second of such comparisons, and every row is drawn where it belongs by now.
#pragma once
#include <cstdint>
#include <mutex>
#include <vector>
class Flow {
 public:
  static constexpr int W = 720, H = 480, HW = W / 2;
  void reset();
  void put(int y, double t, const uint32_t *px);      // a received row of the frame (0..H-1; odd: second field), t: us. Any thread
  bool render(uint32_t *out);                         // the picture at the time of the newest row; false: nothing new. One thread
#ifdef FLOW_TEST
  double miss = 0, hold = 0; std::vector<int> late; int64_t nmiss = 0;      // the older rows, moved, against the new ones at the same time and place
#endif
  bool move = true;
  double speed = 0, fit = 0; int found = 0;           // px a field, px, comparisons in use: for the log
 private:
  struct Row { double t = -1e18; int odd = 0; bool still = false; uint32_t px[W + 2], raw[W]; uint8_t lu[HW], was[HW], lc[HW / 4], fix[HW]; bool any = false; };      // px, lu, lc: without the writing on it; raw, was: as received
  struct New { int y; double t; int slot; };
  struct Seen { float x, y, dx, dy, wx, wy, wxy; double t0, t1; };       // w: how firmly the picture there holds each direction, and both together
  struct Run { int a, b; double t; bool old; };                 // rows a..b-1, received in one go
  std::vector<Run> strips(int gen, int least) const;    // gen 1: the present rows, 0: those before
  void compare(const std::vector<int> &band, const std::vector<int> &slot);
  void learn(Row &n, const Row &o, bool moving) const;
  void clear(int g);
  void solve(double now);
  void shift(double t0, double t1, float x, float y, float &dx, float &dy) const;      // from t0 until t1, at x, y in -1..1
  std::vector<Row> _row = std::vector<Row>(H + 512); std::vector<int> _at, _old, _free; float _dark = 0, _rough = 6, _hue = 5; std::vector<New> _new; std::mutex _m; bool _made = false;
  std::vector<Seen> _seen; double _now = 0; static constexpr int K = 8; static constexpr double kStep = 16683; float _v[2][3][K] = {};     // speeds (px a step) in the last K steps, newest last
  int _far = 0;
  std::vector<uint32_t> _last; std::vector<uint8_t> _good; double _tl = -1e18;      // the last picture without its writing, which of its blocks were real, and its time
};
