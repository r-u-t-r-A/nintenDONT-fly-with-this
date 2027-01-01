// The picture straight onto the screen: a window of our own exactly over the page's picture. The browser in between cost
// 40-60 ms. Touches go through to the page, which says where the picture is and when it wants to draw itself (menu, held still, clip).
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>
#include "inherit.h"
class View {
 public:
  View(); ~View();
  struct Box { int x, y, w, h; bool operator==(const Box &) const = default; };
  static constexpr size_t kHoles = 8;
  // In the page's window; w = 0: away. Again at least every 3 s, else it goes by itself.
  // holes: where the page shows through, because it has something on top of the picture. Counted from the picture's corner.
  void place(int x, int y, int w, int h, std::vector<Box> holes = {});
  bool on() const { return _on; }                  // pictures are wanted here
  std::shared_ptr<std::vector<uint32_t>> buffer(); // to fill and give to show()
  void show(std::shared_ptr<std::vector<uint32_t>> px, int w, int h);
  std::atomic<int> shown{0}; std::atomic<double> last_ms{0};                    // picture given -> on its way to the screen
  std::atomic<bool> flash{false}; std::atomic<double> flash_at{0};         // white for 100 ms every second, to measure the way from screen to camera to here
 private:
  void run(); struct X;
  Mutex _m; std::condition_variable _cv; std::shared_ptr<std::vector<uint32_t>> _px, _spare; int _w = 0, _h = 0; double _t = 0, _seen = 0;
  int _r[4] = {}; std::vector<Box> _holes; bool _moved = false, _stop = false; std::atomic<bool> _on{false}; std::thread _th;
};
