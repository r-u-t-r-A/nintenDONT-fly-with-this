// swrx: analog FPV on a Nintendo Switch's own wifi chip. Short captures (chip.h) are placed in one always-complete video frame
// (stitch.h), which fpvDROID's decoder (GPL-2.0, native/dsp) turns into a picture for the page (web.h, ui/).
// HDZero ("set system hdzero") is received without a break and decoded by hdzero/ (hd.h); both share the page, the window and the chip.
//   swrx IFACE [--ui DIR] [--port 47800] [--lan] [--origin http://HOST:PORT] [--watch MHZ] [--replay PREFIX]
#include "inherit.h"
#include <algorithm>
#include <pthread.h>
#include <sched.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <sstream>
#include <thread>
#include "stitch.h"
#include "video.h"
#include "web.h"
#include "worker.h"
#include "view.h"
#include "hd.h"
namespace {
constexpr int kPiece = 10000; constexpr double kNoise = 34.0 * 34.0;     // per sample, initial gain, no signal (measured)
std::atomic<int> g_cut{0};                                                            // gain steps taken off (about 3 dB each)
double noise() { return std::max(120.0, kNoise * std::pow(0.6, g_cut)); }
struct Ch { const char *name; double mhz; };
const std::vector<Ch> kCh = [] { std::vector<Ch> v; static std::deque<std::string> names; const std::map<char, std::vector<int>> b = {
  {'A', {5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725}}, {'B', {5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866}}, {'E', {5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945}},
  {'F', {5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880}}, {'R', {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917}}};
  for (char c : std::string("ABEFR")) for (int i = 0; i < 8; i++) { names.push_back(std::string(1, c) + char('1' + i)); v.push_back({names.back().c_str(), double(b.at(c)[i])}); } return v; }();
const std::vector<int> kCentres = {5650, 5668, 5686, 5704, 5722, 5740, 5758, 5776, 5794, 5812, 5830, 5848, 5866, 5884, 5902, 5920};   // scan steps
constexpr int kLow = 5645, kHigh = 5925;                                 // MHz the firmware's TUNE command takes
double g_off = -3;                                                       // MHz the receiver sits above the channel
int centre_for(double mhz) { return std::clamp(int(std::lround(mhz + g_off)), kLow, kHigh); }
bool can(double mhz) { return mhz >= kLow && mhz <= kHigh; }
std::string near_name(double mhz) { std::string n; double d = 6; for (auto &c : kCh) if (std::abs(c.mhz - mhz) < d) d = std::abs(c.mhz - mhz), n = c.name; return n; }
struct Found { double mhz; float snr; bool pal; bool hd = false; };
const std::vector<double> kHdCh = {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917, 5705, 5740, 5760, 5800};      // HDZero's channels: R1-R8, E1, F1, F2, F4
std::string esc(const std::string &s) { std::string o; for (char c : s) { if (c == '"' || c == '\\') o += '\\'; if (uint8_t(c) >= 32) o += c; } return o; }
std::string num(double v, int d = 1) { if (!std::isfinite(v)) return "null"; char b[40]; snprintf(b, sizeof b, "%.*f", d, v); return b; }

Mutex g_m; std::condition_variable g_cv; std::deque<std::string> g_cmd; std::atomic<bool> g_quit{false};
struct State { std::string mode = "starting", text; double watch = 0; int tuned = 0, core = 0; double snr = NAN; double pieces_s = 0, fps = 0; int step = 0, steps = 0; std::vector<Found> found; std::vector<float> spec; double span = 20, pct = NAN;
  std::map<std::string, std::string> set{{"antenna", "auto"}, {"colour", "1"}, {"comb", "0"}, {"smooth", "1"}, {"std", "auto"}, {"fast", "1"}, {"osd", "1"}, {"system", "analog"}}; } g_s;
Stitcher g_st; Direct g_di; std::atomic<double> g_shift{0}, g_copy_ms{0}; std::atomic<int> g_gen{0}; std::atomic<bool> g_dense{false}, g_lock{false}, g_colour{false}, g_hd{false};      // g_hd: HDZero has the chip
void on_signal(int) { g_quit = true; }

double power(const Piece &p) { double a = 0; for (size_t i = 0; i < p.x.size(); i += 2) a += std::norm(p.x[i]); return a / (p.x.size() / 2.0); }
float snr_db(double p) { return float(10 * std::log10(std::max(p - noise(), noise() * 0.03) / noise())); }
// Welch, 256 bins over 20 MHz, dB over the noise floor
void spectrum(const Piece &p, std::vector<float> &out) {
  constexpr int N = 256; static std::vector<cf> tw; static std::vector<float> win; if (tw.empty()) { for (int i = 0; i < N; i++) { tw.push_back(std::polar(1.f, float(-2 * M_PI * i / N))); win.push_back(float(.5 - .5 * std::cos(2 * M_PI * i / N))); } }
  std::vector<float> a(N, 0.f); int k = 0;
  for (size_t o = 0; o + N <= p.x.size(); o += 512, k++) {
    cf x[N]; for (int i = 0; i < N; i++) { int r = 0; for (int b = 0; b < 8; b++) r |= (i >> b & 1) << (7 - b); x[r] = p.x[o + i] * win[i]; }
    for (int m = 1; m < N; m *= 2) for (int s = 0; s < N; s += 2 * m) for (int i = 0; i < m; i++) { const cf t = x[s + i + m] * tw[i * (N / 2 / m)]; x[s + i + m] = x[s + i] - t; x[s + i] += t; }
    for (int i = 0; i < N; i++) a[(i + N / 2) % N] += std::norm(x[i]);
  }
  if (out.size() != N) out.assign(N, 0.f);
  const double ref = noise() / (18.0 / 20 * N) * N * N * .375; for (int i = 0; i < N; i++) { const float v = float(10 * std::log10(a[i] / k / ref + 1e-3)); out[i] += (v - out[i]) * .5f; }
}
}  // namespace

static View *g_view = nullptr; static std::atomic<double> g_radio{0};      // g_radio: radio time - now_s(), us
int main(int argc, char **argv) {
  std::string ifn = "wlp1s0", ui = "ui"; int port = 47800; bool lan = false; double first = 0; std::string replay, origin;
  for (int i = 1; i < argc; i++) { const std::string a = argv[i]; auto nx = [&] { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--ui") ui = nx(); else if (a == "--port") port = atoi(nx()); else if (a == "--lan") lan = true; else if (a == "--origin") origin = nx(); else if (a == "--watch") first = atof(nx()); else if (a == "--offset") g_off = atof(nx()); else if (a == "--replay") replay = nx(); else ifn = a; }
  signal(SIGINT, on_signal); signal(SIGTERM, on_signal); signal(SIGPIPE, SIG_IGN);
  g_view = new View;      // never taken down: the program ends with _exit
  std::unique_ptr<Web> webp; try { webp = std::make_unique<Web>(ui, port, lan, [](const std::string &s) {
    if (s.rfind("view ", 0) == 0) { std::istringstream in(s.substr(5)); int x, y, w, h; if (!(in >> x >> y >> w >> h) || w > 4096 || h > 4096) return;
      std::vector<View::Box> holes; for (View::Box b; holes.size() < View::kHoles && in >> b.x >> b.y >> b.w >> b.h;) { const int r = std::min(b.x + std::min(b.w, 4096), w), u = std::min(b.y + std::min(b.h, 4096), h); b.x = std::max(b.x, 0); b.y = std::max(b.y, 0); b.w = r - b.x; b.h = u - b.y; if (b.w > 0 && b.h > 0) holes.push_back(b); }
      g_view->place(x, y, w, h, std::move(holes)); return; }      // where the page has room for the picture
    if (s.rfind("flash ", 0) == 0) { g_view->flash = s == "flash 1"; return; }
    std::lock_guard<std::mutex> l(g_m); if (g_cmd.size() < 32) g_cmd.push_back(s); g_cv.notify_all(); }, origin); } catch (const std::exception &e) { fprintf(stderr, "%s\n", e.what()); return 1; }
  Web &web = *webp;
  if (first) g_cmd.push_back("watch " + std::to_string(first));

  // ---- decode: the frame, over and over, as one unbroken signal ----
  std::thread dec([&] {
    std::unique_ptr<kp::FrontEnd> fe; int gen = -1; size_t at = 0; std::vector<cf> b(4096); std::vector<uint8_t> last; int w = 0, h = 0, warm = 0; double t_fps = now_s(); int n_fps = 0;
    while (!g_quit) {
      if (g_hd) { fe.reset(); n_fps = 0; t_fps = now_s(); std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }      // its pictures come from hd.cpp
      const size_t N = g_st.locked() && (g_dense || g_st.coverage() > 0.6) ? g_st.frame_len() : 0; const double t0 = now_s();
      if (t0 - t_fps > 2) { std::lock_guard<std::mutex> l(g_m); g_s.fps = n_fps / (t0 - t_fps); n_fps = 0; t_fps = t0; }
      if (!N || !web.viewers()) { if (!N) { g_lock = false; fe.reset(); } std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }
      kp::PictureOpts po; bool col; int sf; { std::lock_guard<std::mutex> l(g_m); po.comb = g_s.set["comb"] == "1"; po.smooth_lines = g_s.set["smooth"] == "1"; col = g_s.set["colour"] == "1"; sf = g_s.set["std"] == "ntsc" ? 1 : g_s.set["std"] == "pal" ? 2 : 0; }
      if (g_dense && !g_st.pal()) {       // the picture as it is now, up to 60 times a second
        static int seen = -1; if (gen != g_gen) { gen = g_gen; fe.reset(); g_di.reset(); }
        const double now = g_di.newest; g_lock = g_di.top >= 0 && g_di.coverage(now) > .5 && !g_st.lost(); g_colour = g_di.burst > .7f;
        double begin = 0; const bool whole = g_di.wait_field(40, &begin);      // the moment a field is complete; else (short recordings, holes) 25 times a second
        if (g_fade.on()) {          // rows' brightness against the picture before the loss
          static std::vector<uint32_t> px(size_t(Direct::W) * Direct::H); static float ref[Direct::H]; static bool have = false, wait = false; static int good = 0; const double t = now_s() * 1e6 + g_radio, ph = g_fade.phase(t);
          float row[Direct::H]; g_di.copy(reinterpret_cast<uint8_t *>(px.data())); for (int y = 0; y < Direct::H; y++) { unsigned v = 0; for (int x = 40; x < 680; x += 4) v += px[size_t(y) * Direct::W + size_t(x)] >> 8 & 255; row[y] = float(v) / 160; }
          static double done = 0; if (ph > 4800) { if (wait) fprintf(stderr, "FADE not back in %.0f ms\n", 4800 - g_fade.ms); wait = false; memcpy(ref, row, sizeof ref); have = whole; } else if (have && ph < g_fade.ms) wait = true, good = 0;
          else if (wait && whole) { int c = 0; for (int y = 0; y < Direct::H; y++) c += std::abs(row[y] - ref[y]) < 12; if (c > Direct::H * 9 / 10) { if (!good++) done = ph; } else good = 0; if (good == 3) { wait = false; fprintf(stderr, "FADE back after %.0f ms\n", done - g_fade.ms); } } }
        const int dr = g_di.drawn; if (!g_lock || dr == seen) continue; seen = dr; n_fps++;
        const bool own = g_view->on(); static double page = 0;
        if (own) { auto b = g_view->buffer(); b->resize(size_t(Direct::W) * Direct::H); g_di.copy(reinterpret_cast<uint8_t *>(b->data())); 
          if (static const bool lg = getenv("SWRX_DELAY"); lg && whole) { static double sum = 0, top = 0; static int k = 0; const double a = (now_s() * 1e6 + g_radio - begin - 15254) * 1e-3; sum += a; top = std::max(top, a); if (++k == 120) { fprintf(stderr, "delay: last line on the air -> picture %.1f ms, most %.1f; picture -> screen %.1f ms\n", sum / k, top, g_view->last_ms.load()); sum = top = 0; k = 0; } }
          g_view->show(b, Direct::W, Direct::H); }
        if (!own || now_s() - page > .5) { page = now_s(); auto p = std::make_shared<Picture>(); p->w = Direct::W; p->h = Direct::H; p->ms = std::chrono::duration<double, std::milli>(std::chrono::system_clock::now().time_since_epoch()).count(); p->px.resize(size_t(Direct::W) * Direct::H * 4); g_di.copy(p->px.data()); web.picture(p); }
        continue; }
      if (!fe || gen != g_gen) { gen = g_gen; kp::DecoderOpts d; d.colour = col; d.std_force = sf; at = 0; warm = 5; fe = std::make_unique<kp::FrontEnd>(20e6, g_shift * 1e6, [&](const kp::Frame &f) { if (f.finished()) { w = f.width; h = f.height; last.assign(f.data, f.data + size_t(w) * h * 4); } }, d, po); }
      fe->set_picture(po); last.clear();
      for (size_t i = 0; i < N; i += b.size()) { const size_t m = std::min(b.size(), N - i); g_st.copy(at, b.data(), m); at += m; fe->feed(b.data(), m); } at %= 2 * N;
      const auto st = fe->stats(); g_lock = !st.acquiring && st.lock_recent > .5f; g_colour = st.colour;
      if (warm > 0) { warm--; continue; }
      if (!last.empty() && g_lock) { auto p = std::make_shared<Picture>(); p->w = w; p->h = h; p->ms = std::chrono::duration<double, std::milli>(std::chrono::system_clock::now().time_since_epoch()).count(); p->px = last; for (size_t i = 3; i < p->px.size(); i += 4) p->px[i] = 255; web.picture(p); n_fps++; }
      const double left = (g_dense ? 0.0 : 0.1) - (now_s() - t0); if (left > 0) std::this_thread::sleep_for(std::chrono::duration<double>(left));      // 10 a second at most: new lines come slower than that anyway
    }
  });

  // ---- status ----
  std::thread sta([&] { double at[4] = {}, pct = NAN; int64_t had[4] = {}; unsigned tick = 0; while (!g_quit) { { static bool was = false; for (int i = 0; i < 10 && g_lock == was; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50)); was = g_lock; }      // at once when the picture goes or comes
      { const double t = now_s(); const int64_t g = g_di.got.load(); double &a = at[tick % 4]; int64_t &h = had[tick % 4]; pct = a > 0 ? std::min(100., double(g - h) / (t - a) / (240 * 59.94) * 100) : NAN; a = t; h = g; tick++; }      // of the visible lines, over 2 s
      if (!web.viewers()) continue; std::ostringstream o; { std::lock_guard<std::mutex> l(g_m); const auto &s = g_s;
      o << "{\"ev\":\"status\",\"mode\":\"" << s.mode << "\",\"text\":\"" << esc(s.text) << "\",\"watch_mhz\":" << (s.watch ? num(s.watch, 0) : "null") << ",\"tuned_mhz\":" << (s.tuned ? std::to_string(s.tuned) : "null") << ",\"antenna\":" << s.core << ",\"gain_cut\":" << g_cut << ",\"snr_db\":" << num(s.snr)
        << ",\"lock\":" << (g_lock ? "true" : "false") << ",\"std\":" << (g_hd ? (g_lock ? "\"HDZero\"" : "null") : g_st.locked() ? (g_st.pal() ? "\"PAL\"" : "\"NTSC\"") : "null") << ",\"colour\":" << (g_colour ? "true" : "false") << ",\"pieces_s\":" << num(s.pieces_s) << ",\"refresh_s\":" << (g_hd ? (g_lock ? "0.02" : "null") : g_st.locked() ? num(g_dense && !g_st.pal() ? g_di.refresh_s(g_di.newest) : g_st.refresh_s(), 2) : "null") << ",\"lines_pct\":" << (g_hd ? num(s.mode == "watch" && g_lock ? s.pct : NAN) : s.mode == "watch" && g_dense && g_st.locked() && !g_st.pal() ? num(pct) : "null") << ",\"coverage\":" << num(g_hd ? double(g_lock) : g_dense && !g_st.pal() ? g_di.coverage(g_di.newest) : g_st.coverage(), 3) << ",\"fps\":" << num(s.fps) << ",\"set\":{";
      bool c = false; for (auto &[k, v] : s.set) { o << (c ? "," : "") << "\"" << k << "\":\"" << v << "\""; c = true; } o << "},\"scan\":{\"step\":" << s.step << ",\"steps\":" << s.steps << "},\"found\":["; c = false;
      for (auto &f : s.found) { o << (c ? "," : "") << "{\"mhz\":" << num(f.mhz, 0) << ",\"name\":\"" << near_name(f.mhz) << "\",\"snr\":" << num(f.snr) << ",\"std\":\"" << (f.hd ? "HDZero" : f.pal ? "PAL" : "NTSC") << "\"}"; c = true; } o << "],\"channels\":["; c = false;
      for (auto &k : kCh) { const double off = k.mhz - centre_for(k.mhz); o << (c ? "," : "") << "{\"name\":\"" << k.name << "\",\"mhz\":" << num(k.mhz, 0) << ",\"offset\":" << num(off, 0) << ",\"ok\":" << (can(k.mhz) ? "true" : "false") << "}"; c = true; } o << "],\"spectrum\":";
      if (s.spec.empty()) o << "null"; else { o << "{\"center_mhz\":" << s.tuned << ",\"span_mhz\":" << num(s.span) << ",\"db\":["; c = false; for (float v : s.spec) { o << (c ? "," : "") << num(v); c = true; } o << "]}"; } o << "}"; } web.text(o.str()); } });

  // ---- radio ----
  g_st.set_fast(true); StitchWorker work(g_st);
  // Straight into memory: the levels come back from the workers some pieces later, so a gain step waits for its own result.
  struct { Mutex m; double avg[2] = {0, 0}, snr = NAN; int best = 0, calm = 0, wait = 0, n = 0; } lv;
  static const int longs = getenv("SWRX_LONG") ? atoi(getenv("SWRX_LONG")) : 10752;       // frames in one recording; 0: the short ones
  g_di.mend = getenv("SWRX_MEND") ? atoi(getenv("SWRX_MEND")) != 0 : longs == 0;
  StreamPool pool(g_st, g_di, longs ? 4 : 3, [&](const Piece &p, int cut, double pw) {
    if (static const bool lg = getenv("SWRX_GAIN"); lg) { static std::atomic<int> k{0}; if (++k % 200 == 0) fprintf(stderr, "G core %d cut %d of %d rms %.0f clipped %.4f long %d n %zu\n", p.core, cut, g_cut.load(), std::sqrt(pw), p.clipped, g_st.locked() ? 1 : 0, p.x.size()); }
    { std::lock_guard<std::mutex> l(lv.m); lv.n++; double &a = lv.avg[p.core]; a = a ? a + .1 * (pw - a) : pw;
      if (cut == g_cut && p.core == lv.best) { const double q = snr_db(pw) + 2.6 * cut; lv.snr = std::isfinite(lv.snr) ? lv.snr + .02 * (q - lv.snr) : q;
        const double rms = std::sqrt(pw); if (p.clipped > .003 && rms > 800 && cut < Chip::kMaxCut) { g_cut++; lv.avg[0] *= .5; lv.avg[1] *= .5; lv.calm = 0; } else if (cut && rms < 420) { if (++lv.calm > (g_st.lost() ? 400 : 60)) { g_cut--; lv.avg[0] *= 2; lv.avg[1] *= 2; lv.calm = 0; } } else lv.calm = 0; } }
    if (lv.n % 48 == 0) { std::lock_guard<std::mutex> l(g_m); spectrum(p, g_s.spec); } });
  std::unique_ptr<Chip> chip; FILE *ru = nullptr, *rn = nullptr; double t_open = 0; int n = 0; double t_rate = now_s(), avg[2] = {0, 0}; int fails = 0; double cyc = 7000; uint32_t rl = 0; double rt = 0;
  auto mode = [](const std::string &m, const std::string &t) { std::lock_guard<std::mutex> l(g_m); g_s.mode = m; g_s.text = t; };
  auto grab = [&](int core, int cnt, double when, Piece &p) {
    if (replay.empty()) { chip->capture(core, cnt, g_cut, when, p); return; }
    if (!ru) { ru = fopen((replay + ".u32").c_str(), "rb"); rn = fopen((replay + ".npt").c_str(), "rb"); if (!ru || !rn) throw std::runtime_error("no such recording"); }
    static std::vector<uint32_t> w(2 * kPiece); uint32_t t[2]; auto rd = [&] { return fread(w.data(), 4, w.size(), ru) == w.size() && fread(t, 4, 2, rn) == 2; };
    if (!rd()) { rewind(ru); rewind(rn); g_st.reset(); rl = 0; if (!rd()) throw std::runtime_error("empty recording"); }
    rt += rl ? uint32_t(t[0] - rl) : 0; rl = t[0]; p.t = rt; p.core = 0; p.x.resize(kPiece); for (int i = 0; i < kPiece; i++) p.x[i] = cf((int16_t(w[2 * i]) >> 4) * 16.f + 22, (int16_t(w[2 * i] >> 16) >> 4) * 16.f + 36);
    std::this_thread::sleep_for(std::chrono::milliseconds(12)); };
  { sched_param sp{}; sp.sched_priority = 5; if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp)) fprintf(stderr, "no real-time priority: recordings may start late\n"); }     // sleeps most of the time; late means lost lines
  Piece p;
  std::unique_ptr<Hd> hd; bool dead = false; double t_spec = 0;
  const auto open_chip = [&] { hd.reset(); g_hd = false; chip = std::make_unique<Chip>(ifn); try { chip->prepare(); chip->on_piece([&pool, c = chip.get()](const Raw &r) { pool.push(c, r, g_shift); }); g_dense = chip->can_stream(); } catch (...) { chip.reset(); throw; } };
  const auto want_hd = [&] { std::lock_guard<std::mutex> l(g_m); return replay.empty() && g_s.set["system"] == "hdzero"; };
  const auto open_hd = [&] { if (hd) return; work.drain(); pool.drain(); g_st.reset(); chip.reset(); g_hd = true; g_lock = false; g_colour = true;      // from here on the chip is hd's alone
    hd = std::make_unique<Hd>(ifn, [&web](Hd::Px &b, int w, int h) {
      const bool own = g_view->on(); const size_t n = size_t(w) * size_t(h); static double page = 0;
      const Hd::Px px = b; if (own) { g_view->show(px, w, h); b.reset(); }      // (the window only reads it, and gives it back by buffer(), which this same thread asks for)
      if (const double t = now_s(); web.viewers() && t - page > (own ? 1 : .1)) { page = t; auto q = std::make_shared<Picture>(); q->w = w; q->h = h; q->ms = std::chrono::duration<double, std::milli>(std::chrono::system_clock::now().time_since_epoch()).count(); const auto *p = reinterpret_cast<const uint8_t *>(px->data()); q->px.assign(p, p + 4 * n); web.picture(q); } }); hd->buffer = [] { return g_view->buffer(); }; if (!hd->osd_font(ui + "/osd-font.bmp")) fprintf(stderr, "no OSD: %s/osd-font.bmp is missing or no font\n", ui.c_str()); };      // 2.7 MB each: the page gets ten a second at most, the cores are busy
  while (!g_quit) {
    std::string c; { std::unique_lock<std::mutex> l(g_m); const bool run = g_s.mode == "watch"; if (g_cmd.empty() && !run) g_cv.wait_for(l, std::chrono::milliseconds(200)); if (!g_cmd.empty()) { c = g_cmd.front(); g_cmd.pop_front(); } }
    bool taken = false;
    if (dead) { if (c == "quit") g_quit = true; else std::this_thread::sleep_for(std::chrono::milliseconds(50)); continue; }      // stuck: not one more word to the chip
    try {
      if (!chip && !hd && replay.empty() && now_s() - t_open > 2) { t_open = now_s(); open_chip(); if (g_s.mode == "starting" || g_s.mode == "error") mode("idle", ""); }
      else if (!replay.empty() && g_s.mode == "starting") mode("idle", "");
      if (!chip && !hd && replay.empty()) { if (!c.empty()) { std::lock_guard<std::mutex> l(g_m); if (c == "quit") g_quit = true; else g_cmd.push_front(c); } std::this_thread::sleep_for(std::chrono::milliseconds(100)); continue; }
      taken = true;
      if (!c.empty()) {
        std::istringstream in(c); std::string op, k, v; in >> op >> k >> v; bool ok = true; std::string why;
        if (op == "watch") { const double f = atof(k.c_str()); const int ce = centre_for(f); if (!can(f)) ok = false, why = "this chip cannot tune there";
          else if (want_hd()) { std::string a; { std::lock_guard<std::mutex> l(g_m); a = g_s.set["antenna"]; g_s.watch = f; g_s.tuned = int(std::lround(f)); g_s.mode = "watch"; g_s.text = ""; g_s.spec.clear(); g_s.snr = NAN; g_s.fps = 0; g_s.pct = NAN; } g_lock = false; open_hd(); hd->watch(int(std::lround(f)), a == "auto" ? -1 : a == "1"); }
          else if (hd && (open_chip(), !chip)) ok = false; else if (chip && !chip->tune(ce)) ok = false, why = "the tuner did not settle";
          else { work.drain(); pool.drain(); g_st.set_dense(chip && chip->can_stream()); { std::lock_guard<std::mutex> l(lv.m); lv.avg[0] = lv.avg[1] = 0; lv.snr = NAN; lv.calm = 0; } g_st.reset(); g_st.set_short(chip && chip->rate() > 1.003); g_shift = f - ce; g_gen++; g_cut = 0; avg[0] = avg[1] = 0; std::lock_guard<std::mutex> l(g_m); g_s.watch = f; g_s.tuned = ce; g_s.mode = "watch"; g_s.text = ""; g_s.spec.clear(); } }
        else if (op == "stop" && hd) { g_lock = false; hd->stop(); mode("idle", ""); std::lock_guard<std::mutex> l(g_m); g_s.snr = NAN; g_s.fps = 0; }
        else if (op == "stop") {  work.drain(); pool.drain(); g_st.reset(); mode("idle", ""); }
        else if (op == "quit") g_quit = true;
        else if (op == "set") { static const std::map<std::string, std::string> allow{{"antenna", " 0 1 auto "}, {"colour", " 0 1 "}, {"comb", " 0 1 "}, {"smooth", " 0 1 "}, {"fast", " 0 1 "}, {"osd", " 0 1 "}, {"std", " auto ntsc pal "}, {"system", " analog hdzero "}}; const auto a = allow.find(k); ok = a != allow.end() && !v.empty() && a->second.find(" " + v + " ") != std::string::npos;
          if (ok && k == "system") { std::lock_guard<std::mutex> l(g_m); if (g_s.set[k] != v) { g_s.set[k] = v; g_s.found.clear(); g_s.snr = NAN; g_s.fps = 0; g_lock = false; if (g_s.mode == "watch") g_cmd.push_front("watch " + std::to_string(g_s.watch)); } }      // the same channel, the other way
          else if (ok) { { std::lock_guard<std::mutex> l(g_m); g_s.set[k] = v; } if (k == "std") { work.drain(); pool.drain(); g_st.set_std(v == "ntsc" ? 1 : v == "pal" ? 2 : 0); g_gen++; } if (k == "fast") g_st.set_fast(v == "1"), g_di.fast = v == "1"; if (k == "colour") { g_st.set_colour(v == "1"); g_di.colour = v == "1"; if (!g_dense) g_gen++; } } else why = "not a setting"; }
        else if (op == "scan" && want_hd()) {
          double back; { std::lock_guard<std::mutex> l(g_m); back = g_s.watch; g_s.mode = "scan"; g_s.text = ""; g_s.step = 0; g_s.steps = int(kHdCh.size()); g_s.found.clear(); g_s.spec.clear(); } g_lock = false; open_hd(); hd->stop(); std::vector<Found> f; bool cut = false;
          for (size_t i = 0; i < kHdCh.size() && !g_quit && !cut; i++) { { std::lock_guard<std::mutex> l(g_m); for (auto &q : g_cmd) cut |= q == "stop" || q == "quit" || q.rfind("watch", 0) == 0; g_s.step = int(i) + 1; g_s.tuned = int(kHdCh[i]); } if (cut) break;
            const auto h = hd->listen(int(kHdCh[i])); if (h.quality > .45) f.push_back({kHdCh[i], float(h.snr), false, true}); }
          std::sort(f.begin(), f.end(), [](auto &a, auto &b) { return a.snr > b.snr; }); std::vector<Found> g; for (auto &a : f) { bool dup = false; for (auto &b : g) dup |= std::abs(a.mhz - b.mhz) < 20; if (!dup) g.push_back(a); }      // next to a strong one the same signal is heard again
          hd->stop(); std::lock_guard<std::mutex> l(g_m); g_s.found = g; g_s.mode = "idle"; g_s.text = g.empty() && !cut ? "No HDZero found" : ""; if (!cut) { if (!g.empty()) g_cmd.push_front("watch " + std::to_string(g[0].mhz)); else if (back) g_cmd.push_front("watch " + std::to_string(back)); } }
        else if (op == "scan" && (chip || hd)) { if (!chip) open_chip();
          double back; { std::lock_guard<std::mutex> l(g_m); back = g_s.watch; g_s.mode = "scan"; g_s.text = ""; g_s.steps = int(kCentres.size()); g_s.found.clear(); } work.drain(); pool.drain(); g_st.reset(); std::vector<Found> f;
          bool cut = false; for (size_t i = 0; i < kCentres.size() && !g_quit; i++) { { std::lock_guard<std::mutex> l(g_m); for (auto &q : g_cmd) cut |= q == "stop" || q == "quit" || q.rfind("watch", 0) == 0; } if (cut) break; { std::lock_guard<std::mutex> l(g_m); g_s.step = int(i) + 1; g_s.tuned = kCentres[i]; g_s.spec.clear(); } g_cut = 0; if (!chip->tune(kCentres[i])) continue; std::this_thread::sleep_for(std::chrono::milliseconds(20));
            int hit = 0, pal = 0; double lvl = 0, pw = 0; for (int j = 0; j < 6; j++) { for (int q = 0; q < 4; q++) { grab(j & 1, kPiece, -1, p); if (!p.bad) break; } if (p.bad) continue; if (p.clipped > .01 && g_cut < Chip::kMaxCut) g_cut++; pw = std::max(pw, power(p)); { std::lock_guard<std::mutex> l(g_m); spectrum(p, g_s.spec); } const Sync s = Stitcher::find_sync(p.x, 0, 0); if (s.ok && snr_db(pw) > 3) { hit++; pal += s.pal; lvl += s.blank; } }
            if (hit >= 3) f.push_back({kCentres[i] + lvl / hit + 1.0, snr_db(pw), pal * 2 > hit}); }
          std::sort(f.begin(), f.end(), [](auto &a, auto &b) { return a.snr > b.snr; }); std::vector<Found> g; for (auto &a : f) { bool dup = false; for (auto &b : g) dup |= std::abs(a.mhz - b.mhz) < 14; if (!dup) { double d = 7, m = a.mhz; for (auto &q : kCh) if (can(q.mhz) && std::abs(q.mhz - a.mhz) < d) d = std::abs(q.mhz - a.mhz), m = q.mhz; a.mhz = m; g.push_back(a); } }
          { std::lock_guard<std::mutex> l(g_m); g_s.found = g; g_s.mode = "idle"; g_s.text = g.empty() ? "No analog video found" : ""; if (cut) g_s.text = ""; else if (!g.empty()) g_cmd.push_front("watch " + std::to_string(g[0].mhz)); else if (back) g_cmd.push_front("watch " + std::to_string(back)); } }
        else ok = false, why = "unknown command";
        web.text("{\"ev\":\"reply\",\"cmd\":\"" + esc(op) + "\",\"ok\":" + (ok ? "true" : "false") + ",\"text\":\"" + esc(why) + "\"}"); continue;
      }
      std::string ant; { std::lock_guard<std::mutex> l(g_m); if (g_s.mode != "watch") continue; ant = g_s.set["antenna"]; if (hd) hd->osd = g_s.set["osd"] == "1"; }
      if (hd) {
        const auto h = hd->tick(ant == "auto" ? -1 : ant == "1"); g_lock = h.lock; const double t = now_s(); const bool sp = t - t_spec > .5 && web.viewers() && [&] { double r; if (!hd->samples(p.x, r)) return false; std::lock_guard<std::mutex> l(g_m); g_s.span = r; spectrum(p, g_s.spec); return true; }(); if (sp) t_spec = t;
        { std::lock_guard<std::mutex> l(g_m); g_s.core = h.ant; g_s.snr = h.lock ? h.snr : NAN; g_s.fps = h.fps; g_s.pieces_s = h.fps; if (const double q = std::min(100., h.fps / h.full * 100); std::isfinite(g_s.pct)) g_s.pct += .02 * (q - g_s.pct); else if (q > 0) g_s.pct = q; }      // (over 2 s: single ones jump with each change of gain)
        if (static const bool lg = getenv("SWRX_RATE"); lg && t - t_rate > 2) { const double dt = t - t_rate; t_rate = t; static Hd::Now before; if (h.pictures < before.pictures) before = {}; int tuned; { std::lock_guard<std::mutex> l(g_m); tuned = g_s.tuned; } fprintf(stderr, "HDZero %d %s %.1f pictures/s, bad blocks %.2f %%, evm %.1f dB, level %.0f, antenna %d, %d steps off, %.3f MS/s, lost %.0f ms, behind %.0f ms, copying %.0f ms/s%s, shown %d, picture -> screen %.1f ms%s\n", tuned, h.mode, h.fps, h.bad, h.evm, h.level, h.ant, h.cut, h.mhz, double(h.lost) * 30 / h.mhz / 1e3, h.behind, std::max(0., h.copy - before.copy) / dt * 1e3, h.stale ? " (OLD DATA OUT OF THE CACHE)" : "", g_view->shown.exchange(0), g_view->last_ms.load(), h.pictures == before.pictures ? (" | NO PICTURE: " + Hd::why(h, before)).c_str() : ""); before = h; }
        fails = 0; std::this_thread::sleep_for(std::chrono::milliseconds(40)); continue;
      }
      if (chip && chip->can_stream()) {
        static int turn = 0; int best; { std::lock_guard<std::mutex> l(lv.m); if (lv.avg[lv.best ^ 1] > 1.4 * lv.avg[lv.best]) lv.best ^= 1; if (ant != "auto") lv.best = ant == "1"; best = lv.best; }
        const bool probe = ant == "auto" && ++turn >= 24; if (probe) turn = 0;
        if (!web.viewers()) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); }
        static const int more = getenv("SWRX_MORE") ? atoi(getenv("SWRX_MORE")) : 3; static const bool aim = !getenv("SWRX_NOAIM"); Raw r[Chip::kLongPieces]; const auto ck = g_st.clock(); chip->mark[3] = now_s() * 1e6;
        const Chip::Plan pl = [&](double t, double us) { return aim ? g_di.plan(ck, t, us) : -1.; }; const Chip::Taken tk = [&](double t, double us) { g_di.taken(ck, t, us); };
        static double checked = 0; if (ck.ok && !ck.lost && now_s() - checked > 10) { if (checked) g_di.check(false); checked = now_s(); }
        const int got = longs && ck.ok ? chip->long_stream(best ^ int(probe), g_cut, longs, [&](double t) { return g_di.field(ck, t); }, pl, tk, r) : chip->stream(best ^ int(probe), g_cut, more, pl, tk, r);
        chip->mark[0] = now_s() * 1e6; for (int i = 0; i < got; i++) pool.push(chip.get(), r[i], g_shift); n += got + chip->early.exchange(0); chip->mark[1] = now_s() * 1e6;
        fails = 0; if (now_s() - t_rate > 2) { std::lock_guard<std::mutex> l(lv.m); std::lock_guard<std::mutex> k(g_m); g_s.pieces_s = n / (now_s() - t_rate); n = 0; t_rate = now_s(); g_s.core = lv.best; g_s.snr = lv.snr; if (getenv("SWRX_RATE")) { const auto wt = g_di.waits(); fprintf(stderr, "recorded %.0f ms/s, %d pauses, %d recordings, %d late, %d too fast, %.4f MHz | ", chip->long_us / 2e3, chip->long_stalls, chip->long_n, chip->long_late, chip->long_fast, 20 * chip->rate() * chip->_fine); chip->long_n = chip->long_late = chip->long_fast = 0; chip->long_us = 0; chip->long_stalls = 0; fprintf(stderr, "pieces %.0f/s dropped %d off the grid %d (%d read too late), top %d, burst %.2f, lines %d (%d different), painted %.0f/s | row waits mean %.0f p99 %.0f max %.0f ms | late starts %d, %.0f us | motion %.1f px fit %.1f of %d, %.1f ms | threads %%: unpack %d measure %d wait %d draw %d\n", g_s.pieces_s, pool.dropped.exchange(0), pool.lost.exchange(0), pool.lost_late.exchange(0), g_di.top.load(), g_di.burst.load(), g_di.drawn.exchange(0), g_di.fresh.exchange(0), web.acks.exchange(0) / 2.0, wt.mean, wt.p99, wt.most, chip->late_n, chip->late_us / std::max(1, chip->late_n), g_di.flow.speed, g_di.flow.fit, g_di.flow.found, g_copy_ms.load(), int(pool.us[0].exchange(0) / 20000), int(pool.us[1].exchange(0) / 20000), int(pool.us[2].exchange(0) / 20000), int(pool.us[3].exchange(0) / 20000)); chip->late_n = 0; chip->late_us = 0; if (getenv("SWRX_ROWCOUNT")) { std::string h; for (int f = 0; f < 2; f++) { h += f ? " | " : ""; for (int r = 0; r < 24; r++) { int c = 0; for (int i = 0; i < 10; i++) c += g_di.by_row[20 * r + 2 * i + f].exchange(0); h += " " + std::to_string(c / 6); } } fprintf(stderr, "rows%s\n", h.c_str()); } } }
        g_radio = chip->clock_offset(); chip->mark[2] = now_s() * 1e6;
        continue;
      }
      // Reflections fade each antenna for 50-250 ms. Auto looks at the other one every 6th piece (every 24th while it is far weaker) and moves for 1.5 dB.
      static int best = 0, turn = 0; if (avg[best ^ 1] > 1.4 * avg[best]) best ^= 1;
      int core = ant == "1" ? 1 : ant == "0" ? 0 : best; const bool probe = ant == "auto" && ++turn >= (avg[best ^ 1] < .2 * avg[best] && avg[best ^ 1] > 0 ? 24 : 6); if (probe) core ^= 1, turn = 0;
      if (!web.viewers()) { std::this_thread::sleep_for(std::chrono::milliseconds(50)); }
      double when = -1; int cnt = kPiece;
      if (chip && g_st.locked()) { cnt = g_st.piece_samples(); when = g_st.plan(chip->earliest(), cyc); const double w = when - chip->earliest() - 300; if (when >= 0 && w > 0) std::this_thread::sleep_for(std::chrono::duration<double, std::micro>(w)); }
      const int used = g_cut; const double t1 = now_s(), gap = when >= 0 && chip ? std::max(0.0, when - chip->earliest()) : 0; grab(core, cnt, when, p); if (p.bad) { g_st.unplan(); continue; } cyc += .02 * ((now_s() - t1) * 1e6 - gap - cyc);
      const double pw = power(p); n++; fails = 0;
      // Gain: a level under the converter's limit, changed one step at a time. The next pieces show the result.
      if (!probe) { static int calm = 0; const double rms = std::sqrt(pw); if (p.clipped > .003 && g_cut < Chip::kMaxCut) { g_cut++; avg[0] *= .5; avg[1] *= .5; calm = 0; } else if (g_cut && rms < 420) { if (++calm > 10) { g_cut--; avg[0] *= 2; avg[1] *= 2; calm = 0; } } else calm = 0; }
      const bool weak = probe && pw < .5 * avg[core ^ 1] && snr_db(pw) + 2.6 * used < 22;      // a good picture either way: keep it avg[core] = avg[core] ? avg[core] + (probe ? 1. : .5) * (pw - avg[core]) : pw; 
      { std::lock_guard<std::mutex> l(g_m); if (!probe) { g_s.core = core; const double q = snr_db(pw) + 2.6 * used; g_s.snr = std::isfinite(g_s.snr) ? g_s.snr + .1 * (q - g_s.snr) : q; } if (n % 8 == 0) spectrum(p, g_s.spec); }
      if (!weak) work.push(std::move(p), g_shift);
      if (now_s() - t_rate > 2) { std::lock_guard<std::mutex> l(g_m); g_s.pieces_s = n / (now_s() - t_rate); n = 0; t_rate = now_s(); }
    } catch (const Hd::Stuck &e) { fprintf(stderr, "STOP: %s. Nothing more is asked of the chip. Do not load the driver again: restart the Switch.\n", e.what()); dead = true; g_lock = false; mode("error", "The wifi chip has stopped answering. Restart the Switch.");
    } catch (const std::exception &e) { fprintf(stderr, "radio: %s\n", e.what()); if (!strcmp(e.what(), "The chip lost the frequency")) { std::lock_guard<std::mutex> l(g_m); if (g_s.mode == "watch") { g_cmd.push_front("watch " + std::to_string(g_s.watch)); continue; } } { std::lock_guard<std::mutex> l(g_m); if (!taken && !c.empty()) g_cmd.push_front(c); if (g_s.mode == "scan") g_s.mode = "idle", g_s.text = std::string("Scan stopped: ") + e.what(); } if (++fails > 3 || !chip) { pool.drain(); chip.reset(); hd.reset(); g_hd = false; double b; { std::lock_guard<std::mutex> l(g_m); b = g_s.mode == "watch" ? g_s.watch : 0; g_s.mode = "error"; g_s.text = e.what(); if (b) g_cmd.push_back("watch " + std::to_string(b)); } g_st.reset(); fails = 0; std::this_thread::sleep_for(std::chrono::milliseconds(300)); } }
  }
  hd.reset();      // gives the firmware its own channel again
  if (chip) { try { chip->tune(0); } catch (const std::exception &) {} }      // the firmware's own channel again
  dec.join(); sta.join(); fflush(nullptr); _exit(0);
}
