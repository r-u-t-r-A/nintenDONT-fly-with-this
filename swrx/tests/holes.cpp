// The picture's window and the holes in it, on a PC without a Switch: a red page, a green picture over it, pixels read back.
//   sed 's/defined(__aarch64__) && //' src/view.cpp > /tmp/view_pc.cpp
//   g++ -std=c++20 -Isrc tests/holes.cpp /tmp/view_pc.cpp -lX11 -lXext -ldl -pthread -o /tmp/holes && xvfb-run -s "-screen 0 1280x720x24" /tmp/holes
#include "view.h"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <cstdio>
#include <dlfcn.h>
#include <unistd.h>
static Display *d; static int bad = 0;
static void is(const char *what, int x, int y, unsigned long want) {
  XImage *i = XGetImage(d, DefaultRootWindow(d), x, y, 1, 1, AllPlanes, ZPixmap); const unsigned long p = XGetPixel(i, 0, 0) & 0xffffff; XDestroyImage(i);
  const bool ok = p == want; bad += !ok; printf("%s %-34s %06lx%s\n", ok ? "ok  " : "FAIL", what, p, ok ? "" : "  (wrong)");
}
int main() {
  d = XOpenDisplay(nullptr); if (!d) return 2; const unsigned long red = 0xff0000, green = 0x00ff00;
  Window w = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 1280, 720, 0, 0, red); XClassHint c{const_cast<char *>("chromium"), const_cast<char *>("Chromium")}; XSetClassHint(d, w, &c); XMapWindow(d, w);
  // No compiz here to paint the page onto the overlay layer again when a part of it comes free: a red background does that.
  if (void *l = dlopen("libXcomposite.so.1", RTLD_NOW)) { auto get = reinterpret_cast<Window (*)(Display *, Window)>(dlsym(l, "XCompositeGetOverlayWindow")); const Window o = get(d, DefaultRootWindow(d)); XSetWindowBackground(d, o, red); XClearWindow(d, o); }
  XSync(d, False); usleep(200000);
  View v; auto go = [&](std::vector<View::Box> h, int x = 160, int wd = 960) {
    v.place(x, 0, wd, 720, h); usleep(700000);
    for (int i = 0; i < 20; i++) { auto b = v.buffer(); b->assign(720 * 480, 0xff00ff00); v.show(b, 720, 480); usleep(20000); } XSync(d, False); };
  go({}); is("picture", 640, 360, green); is("beside it", 50, 360, red); is("no hole yet", 200, 700, green);
  go({{0, 520, 100, 200}, {860, 520, 100, 200}}); is("left hole shows the page", 200, 700, red); is("right hole", 1100, 700, red); is("between them", 640, 700, green); is("above a hole", 200, 500, green);
  go({{0, 520, 50, 200}}); is("smaller hole", 200, 700, red); is("the rest is closed again", 230, 700, green); is("right one closed", 1100, 700, green);
  go({{0, 520, 50, 200}}, 300, 640); is("window moved, hole with it", 320, 700, red); is("old place", 200, 700, red); is("picture", 640, 700, green);
  go({}, 300, 640); is("all closed", 320, 700, green);
  v.place(0, 0, 0, 0); usleep(600000); is("picture away", 640, 360, red);
  printf(bad ? "%d wrong\n" : "all as expected\n", bad); return bad != 0;
}
