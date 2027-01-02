#include "view.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void View::place(int x, int y, int w, int h, std::vector<Box> holes) { std::lock_guard<std::mutex> l(_m); const int r[4] = {x, y, w, h}; _seen = now(); if (memcmp(r, _r, sizeof r) || holes != _holes) { memcpy(_r, r, sizeof r); _holes = std::move(holes); _moved = true; if (w <= 0) _on = false; _cv.notify_all(); } }
std::shared_ptr<std::vector<uint32_t>> View::buffer() { std::lock_guard<std::mutex> l(_m); auto p = std::move(_spare); _spare.reset(); return p ? p : std::make_shared<std::vector<uint32_t>>(); }
void View::show(std::shared_ptr<std::vector<uint32_t>> px, int w, int h) { std::lock_guard<std::mutex> l(_m); if (_px) _spare = std::move(_px); _px = std::move(px); _w = w; _h = h; _t = now(); _cv.notify_all(); }
View::~View() { { std::lock_guard<std::mutex> l(_m); _stop = true; _cv.notify_all(); } if (_th.joinable()) _th.join(); }
#if defined(__aarch64__) && __has_include(<X11/extensions/shape.h>)
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/shape.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
// Only what is used of EGL and GLES 2; the Switch has the libraries but not their headers.
#define FNS(F) F(void *, eglGetDisplay, (void *)) F(unsigned, eglInitialize, (void *, int *, int *)) F(unsigned, eglBindAPI, (unsigned)) F(unsigned, eglChooseConfig, (void *, const int *, void **, int, int *)) \
  F(unsigned, eglGetConfigAttrib, (void *, void *, int, int *)) F(void *, eglCreateContext, (void *, void *, void *, const int *)) F(void *, eglCreateWindowSurface, (void *, void *, unsigned long, const int *)) \
  F(unsigned, eglMakeCurrent, (void *, void *, void *, void *)) F(unsigned, eglSwapInterval, (void *, int)) F(unsigned, eglSwapBuffers, (void *, void *)) F(unsigned, eglDestroySurface, (void *, void *)) F(int, eglGetError, ())
#define FNG(F) F(unsigned, glCreateShader, (unsigned)) F(void, glShaderSource, (unsigned, int, const char *const *, const int *)) F(void, glCompileShader, (unsigned)) F(unsigned, glCreateProgram, ()) F(void, glAttachShader, (unsigned, unsigned)) \
  F(void, glBindAttribLocation, (unsigned, unsigned, const char *)) F(void, glLinkProgram, (unsigned)) F(void, glUseProgram, (unsigned)) F(void, glGenTextures, (int, unsigned *)) F(void, glBindTexture, (unsigned, unsigned)) F(void, glTexParameteri, (unsigned, unsigned, int)) \
  F(void, glTexImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void *)) F(void, glTexSubImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void *)) F(void, glViewport, (int, int, int, int)) \
  F(void, glVertexAttribPointer, (unsigned, int, unsigned, unsigned char, int, const void *)) F(void, glEnableVertexAttribArray, (unsigned)) F(void, glDrawArrays, (unsigned, int, int)) F(void, glClearColor, (float, float, float, float)) F(void, glClear, (unsigned)) F(void, glFinish, ()) F(void, glGetProgramiv, (unsigned, unsigned, int *))
static std::atomic<int> x_errors{0};
struct View::X {
#define D(r, n, a) r (*n) a = nullptr;
  FNS(D) FNG(D)
#undef D
  Display *d = nullptr; void *ed = nullptr, *cfg = nullptr, *ctx = nullptr, *surf = nullptr; XVisualInfo vi{}; Window win = 0, page = 0, over = 0; int ox = 0, oy = 0; unsigned tex = 0; int tw = 0, th = 0;
  bool open() {
    if (ctx) return true;
    void *e = dlopen("libEGL.so.1", RTLD_NOW), *g = dlopen("libGLESv2.so.2", RTLD_NOW); if (!e || !g) return no("no EGL");
#define L(r, n, a) if (!(n = reinterpret_cast<r (*) a>(dlsym(e, #n)))) return no(#n);
    FNS(L)
#undef L
#define L(r, n, a) if (!(n = reinterpret_cast<r (*) a>(dlsym(g, #n)))) return no(#n);
    FNG(L)
#undef L
    XSetErrorHandler([](Display *, XErrorEvent *) { x_errors++; return 0; });           // the page's window may go at any time
    if (!d && !(d = XOpenDisplay(nullptr))) return no("no display");
    ed = eglGetDisplay(d); if (!ed || !eglInitialize(ed, nullptr, nullptr) || !eglBindAPI(0x30A0)) return no("eglInitialize");
    const int want[] = {0x3033, 4, 0x3040, 4, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3038}; void *cs[64]; int n = 0, id = 0; eglChooseConfig(ed, want, cs, 64, &n);
    for (int i = 0; i < n && !cfg; i++) { eglGetConfigAttrib(ed, cs[i], 0x302E, &id); XVisualInfo q{}; q.visualid = VisualID(id); int m = 0; XVisualInfo *v = XGetVisualInfo(d, VisualIDMask, &q, &m); if (v && m && v->depth == 24) { vi = *v; cfg = cs[i]; } if (v) XFree(v); }
    if (!cfg) return no("no config");
    const int ca[] = {0x3098, 2, 0x3038}; ctx = eglCreateContext(ed, cfg, nullptr, ca); return ctx || no("no context");
  }
  static bool no(const char *w) { fprintf(stderr, "view: %s\n", w); return false; }
  Window find(Window w, int depth) {              // the page's own full-screen window
    XWindowAttributes a; if (!XGetWindowAttributes(d, w, &a)) return 0;
    XClassHint h{}; if (a.map_state == IsViewable && a.width >= 640 && XGetClassHint(d, w, &h)) { const std::string c = std::string(h.res_name ? h.res_name : "") + " " + (h.res_class ? h.res_class : ""); XFree(h.res_name); XFree(h.res_class); if (c.find("hrom") != std::string::npos || c.find("127.0.0.1") != std::string::npos) return w; }
    if (!depth) return 0; Window r, p, *k = nullptr, f = 0; unsigned n = 0; if (!XQueryTree(d, w, &r, &p, &k, &n)) return 0; for (unsigned i = n; i-- && !f;) f = find(k[i], depth - 1); if (k) XFree(k); return f;
  }
  void away() { if (surf) { eglMakeCurrent(ed, nullptr, nullptr, nullptr); eglDestroySurface(ed, surf); surf = nullptr; } if (win) { XDestroyWindow(d, win); win = 0; } if (d) XSync(d, False); }
  // The window's shape: all of it less the holes. Only when it changed, the server works out every picture's clipping from it.
  std::vector<Box> cut; int cw = 0, ch = 0;
  void shape(const int *r, const std::vector<Box> &holes, bool fresh) {
    if (!fresh && holes == cut && r[2] == cw && r[3] == ch) return;
    if (holes.empty()) { if (!fresh) XShapeCombineMask(d, win, ShapeBounding, 0, 0, None, ShapeSet); }
    else {
      XRectangle all{0, 0, static_cast<unsigned short>(r[2]), static_cast<unsigned short>(r[3])}; XShapeCombineRectangles(d, win, ShapeBounding, 0, 0, &all, 1, ShapeSet, Unsorted);
      std::vector<XRectangle> q; for (const Box &b : holes) q.push_back({short(b.x), short(b.y), static_cast<unsigned short>(b.w), static_cast<unsigned short>(b.h)});
      XShapeCombineRectangles(d, win, ShapeBounding, 0, 0, q.data(), int(q.size()), ShapeSubtract, Unsorted);
    }
    cut = holes; cw = r[2]; ch = r[3];
  }
  bool put(const int *r, const std::vector<Box> &holes) {
    if (!open()) return false;
    if (!win) {
      page = find(DefaultRootWindow(d), 4); if (!page) return no("the page's window was not found");
      // Not in the page's window but in the layer the window manager paints on, above its output: compiz passed on 29 pictures a second of 60.
      if (!over) { void *c = dlopen("libXcomposite.so.1", RTLD_NOW); auto get = c ? reinterpret_cast<Window (*)(Display *, Window)>(dlsym(c, "XCompositeGetOverlayWindow")) : nullptr; over = get ? get(d, DefaultRootWindow(d)) : 0; if (!over) no("no overlay layer: in the page's window, slower"); }
      const Window in = over ? over : page; ox = oy = 0; if (over) { Window ch; XTranslateCoordinates(d, page, DefaultRootWindow(d), 0, 0, &ox, &oy, &ch); }
      XSetWindowAttributes s{}; s.override_redirect = True; s.colormap = XCreateColormap(d, in, vi.visual, AllocNone); s.background_pixel = 0; s.border_pixel = 0; x_errors = 0;
      win = XCreateWindow(d, in, ox + r[0], oy + r[1], unsigned(r[2]), unsigned(r[3]), 0, vi.depth, InputOutput, vi.visual, CWOverrideRedirect | CWColormap | CWBackPixel | CWBorderPixel, &s);
      XShapeCombineRectangles(d, win, ShapeInput, 0, 0, nullptr, 0, ShapeSet, Unsorted); shape(r, holes, true); XMapRaised(d, win); XSync(d, False); if (x_errors) { win = 0; return no("no window"); }
      surf = eglCreateWindowSurface(ed, cfg, win, nullptr); if (!surf || !eglMakeCurrent(ed, surf, surf, ctx)) { no("no surface"); away(); return false; }
      static const int sync = getenv("SWRX_VSYNC") ? atoi(getenv("SWRX_VSYNC")) : 0; eglSwapInterval(ed, sync); if (!tex) program();
    } else XMoveResizeWindow(d, win, ox + r[0], oy + r[1], unsigned(r[2]), unsigned(r[3])), shape(r, holes, false), XRaiseWindow(d, win), XSync(d, False);
    glViewport(0, 0, r[2], r[3]); return true;
  }
  void program() {
    const char *v = "attribute vec2 p;varying vec2 t;void main(){t=vec2(p.x*.5+.5,.5-p.y*.5);gl_Position=vec4(p,0.,1.);}", *f = "precision mediump float;varying vec2 t;uniform sampler2D s;void main(){gl_FragColor=vec4(texture2D(s,t).rgb,1.);}";
    const unsigned a = glCreateShader(0x8B31), b = glCreateShader(0x8B30), g = glCreateProgram(); glShaderSource(a, 1, &v, nullptr); glCompileShader(a); glShaderSource(b, 1, &f, nullptr); glCompileShader(b); glAttachShader(g, a); glAttachShader(g, b); glBindAttribLocation(g, 0, "p"); glLinkProgram(g);
    int ok = 0; glGetProgramiv(g, 0x8B82, &ok); if (!ok) no("shader"); glUseProgram(g); static const float q[] = {-1, -1, 1, -1, -1, 1, 1, 1}; glVertexAttribPointer(0, 2, 0x1406, 0, 0, q); glEnableVertexAttribArray(0);
    glGenTextures(1, &tex); glBindTexture(0x0DE1, tex); for (unsigned k : {0x2800u, 0x2801u}) glTexParameteri(0x0DE1, k, 0x2601); for (unsigned k : {0x2802u, 0x2803u}) glTexParameteri(0x0DE1, k, 0x812F);
  }
  bool draw(const uint32_t *px, int w, int h, bool white) {
    if (white) { glClearColor(1, 1, 1, 1); glClear(0x4000); }
    else { if (tw != w || th != h) glTexImage2D(0x0DE1, 0, 0x1908, tw = w, th = h, 0, 0x1908, 0x1401, px); else glTexSubImage2D(0x0DE1, 0, 0, 0, w, h, 0x1908, 0x1401, px); glDrawArrays(5, 0, 4); }
    const bool ok = eglSwapBuffers(ed, surf); glFinish(); return ok && !x_errors;       // finished: no picture waits behind another
  }
};
View::View() { if (getenv("DISPLAY") && !(getenv("SWRX_VIEW") && !atoi(getenv("SWRX_VIEW")))) _th = std::thread([this] { run(); }); }
void View::run() {
  setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), -15); pthread_setname_np(pthread_self(), "view");      // little work, and seen at once when it waits for the decoders
  X x; double again = 0; std::unique_lock<std::mutex> l(_m);
  while (!_stop) {
    _cv.wait_for(l, std::chrono::milliseconds(200), [&] { return _stop || _px || _moved; });
    const bool want = _r[2] > 0 && now() - _seen < 3;
    if (!want) { _px.reset(); _moved = false; _on = false; if (x.win) { l.unlock(); x.away(); l.lock(); } continue; }
    if ((_moved || !x.win) && now() > again) { int r[4]; memcpy(r, _r, sizeof r); const auto holes = _holes; _moved = false; l.unlock(); const bool ok = x.put(r, holes); l.lock(); if (!ok) again = now() + 2; _on = ok; }
    if (!_px || !x.win) { _px.reset(); continue; }
    auto p = std::move(_px); _px.reset(); const int w = _w, h = _h; const double t = _t; l.unlock();
    bool white = false; if (flash) { const double n = now(); static double at = 0; if (n - at > 1) at = n; white = n - at < .1; if (white && at != flash_at) flash_at = at; }
    const bool ok = x.draw(p->data(), w, h, white); shown++; last_ms = last_ms + .05 * ((now() - t) * 1e3 - last_ms);
    l.lock(); if (!_spare) _spare = std::move(p); if (!ok) { fprintf(stderr, "view: lost its window\n"); l.unlock(); x.away(); l.lock(); _on = false; again = now() + 1; }
  }
  l.unlock(); if (x.win) x.away();
}
#else
struct View::X {};
View::View() {}
void View::run() {}
#endif
