#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <thread>

#include "../hdz/hdz.h"
#include "chip.h"
#include "fake.h"
#include "receiver.h"
#include "synth.h"
#include "osd.h"

using namespace rx;

namespace {

const char *USAGE = R"(hdzrx decode FILE [options]          a recording -> pictures: OUT.frames of e40.py (with OUT.json beside it), or a
                                     dump of the host buffer by e32.py (FILE.bin, FILE.txt), or what the app wrote with SWRX_HDDUMP (.ring)
hdzrx live [chip options] [options]  the Switch's chip, op 17, until Ctrl-C or --seconds. As root, firmware with op 17
                                     loaded, NetworkManager off the chip, swrx stopped. Receives only
hdzrx memtest DEVICE                 how fast the 4 MB host buffer (/dev/swdma) can be copied out (reads only)
hdzrx bench [FILE | synth options] [options]   CPU per second of signal, per stage and per thread
made-up signals, on any PC:
hdzrx synth OUT.bin [synth options]  write a stream (OUT.bin, OUT.txt)
hdzrx check [synth options] [options] stream -> receiver -> compared cell by cell
hdzrx ring [synth options] [options] the same through a ring in real time
hdzrx fake [synth, chip, fake options] [options]   the whole of `live` against a stand-in for the chip, in real time

options  --rate MS/s (decode of .bin, check: 24.8; else from the chip)  --exact (do not measure the rate)  --follow PPM (15)
         --taps N (8)  --cut X  --beta X  --no-align  --gap-add SAMPLES  --gap-dirty SAMPLES (16)
         --no-fit (first words by the tables only)  --strips ROWS  --no-hide  --mark-us US (4: longer gaps count as lost)  --one-thread  --repeat N
         --ppm PREFIX (pictures to files)  --raw (RGBX pictures, 960 x 720, to stdout; the reports go to stderr)
         --osd FONT.bmp (the flight controller's OSD drawn into the pictures: ../ui/osd-font.bmp; and its last state as text)
         .bin only: --gaps FILE.txt  --gap-us US (1.7: where the chip's times agree within 2.6)  --skip FRAMES (2)
chip     --if wlp1s0  --mhz 5658  --ant 1  --gains 7 or 14 numbers  --limit N (76: 24.8 MS/s at 5658)  --ms MS a recording (1000)
         --window 350  --batch 8  --no-overlap  --threshold 30  --chip-ppm 520  --seconds S
         --save PATH (the last 0.95 s as PATH.ring and .txt, 100 MB; for decode)
synth    --rate  --off PPM  --frames N  --snr DB  --carrier HZ  --level LSB  --droop DB  --echo X  --gap-every SAMPLES
         --gap-us US  --gap-jitter US  --gap-told US  --lead SYMBOLS  --seed N
         --pair SAMPLES (a second restart after each)  --gap-stall SAMPLES  --stall-us US (the recorder rests now and then)
         check only: --hole-every FRAMES  --hole FRAMES (16384; lost by a slow reader)  --whole (first words not damaged)
fake     --stall-every MS  --no-rate-every N  --moved-every N  --dead-at N  --pause-ms MS (15)  --runs 132-735,104-106  --stall-ms MS
         --sleep-every MS  --sleep-ms MS (60; the chip's reader sleeps)
)";

struct Args {
  std::string mode, file;
  std::map<std::string, std::string> v;
  bool has(const char *k) const { return v.count(k); }
  double num(const char *k, double d) const { auto i = v.find(k); return i == v.end() ? d : std::stod(i->second); }
  std::string str(const char *k) const { auto i = v.find(k); return i == v.end() ? "" : i->second; }
};

Args parse(int n, char **a) {
  static const char *flags[] = {"exact", "no-align", "one-thread", "raw", "no-fit", "no-overlap", "whole", "no-hide"};
  Args r;
  if (n > 1) r.mode = a[1];
  for (int i = 2; i < n; i++) {
    std::string s = a[i];
    if (s.rfind("--", 0)) { r.file = s; continue; }
    s = s.substr(2);
    if (std::any_of(std::begin(flags), std::end(flags), [&](const char *f) { return s == f; })) r.v[s] = "1";
    else if (i + 1 < n) r.v[s] = a[++i];
    else throw std::invalid_argument("--" + s + " needs a value");
  }
  return r;
}

Options options(const Args &a) {
  Options o;
  o.rate = a.num("rate", 24.8) * 1e6, o.measure_rate = !a.has("exact"), o.follow_ppm = a.num("follow", 15);
  o.filter.taps = int(a.num("taps", o.filter.taps)), o.filter.cut = a.num("cut", o.filter.cut), o.filter.beta = a.num("beta", o.filter.beta);
  o.gap_add = a.num("gap-add", 0), o.gap_dirty = int(a.num("gap-dirty", o.gap_dirty)), o.align = !a.has("no-align"), o.strips = int(a.num("strips", 0)), o.threads = !a.has("one-thread"), o.fit_first = !a.has("no-fit");
  o.hide = !a.has("no-hide"), o.mark_us = a.num("mark-us", o.mark_us);
  return o;
}

SynthSpec spec(const Args &a) {
  SynthSpec s;
  s.rate = a.num("rate", 24.8) * 1e6, s.ppm = a.num("off", 0), s.frames = int(a.num("frames", 12)), s.lead = int(a.num("lead", 40));
  s.snr_db = a.num("snr", 30), s.carrier_hz = a.num("carrier", 5e3), s.level = a.num("level", 180), s.droop_db = a.num("droop", 0), s.echo = a.num("echo", 0);
  s.gap_every = a.num("gap-every", 0), s.gap_us = a.num("gap-us", 2), s.gap_jitter_us = a.num("gap-jitter", 0), s.gap_told_us = a.num("gap-told", -1);
  s.pair = a.num("pair", 0), s.stall_every = a.num("gap-stall", 0), s.stall_us = a.num("stall-us", 150), s.seed = uint32_t(a.num("seed", 1)), s.damage = !a.has("whole");
  return s;
}

// "([(sample, us), ...], end)": where the recorder started and when by the chip's timer, as e32.py writes it. The
// timer has steps of 1 us (25 samples): it only says how long a gap is to within that
struct Starts { std::vector<std::pair<double, double>> at; double end = 0; };
Starts read_starts(const std::string &p) {
  std::ifstream f(p);
  Starts s;
  if (!f) return s;
  const std::string t{std::istreambuf_iterator<char>(f), {}};
  std::vector<double> n;
  for (size_t i = 0; i < t.size();) {
    if (isdigit(static_cast<unsigned char>(t[i])) || t[i] == '-') { char *e; n.push_back(std::strtod(&t[i], &e)); i = size_t(e - t.data()); }
    else i++;
  }
  for (size_t i = 0; i + 2 < n.size(); i += 2) s.at.push_back({n[i], n[i + 1]});
  if (n.size() % 2) s.end = n.back();
  return s;
}

void write_ppm(const std::string &p, const uint8_t *rgbx, const hdz::Mode &m) {
  std::ofstream f(p, std::ios::binary);
  f << "P6\n" << m.w << " " << m.h << "\n255\n";
  std::vector<char> b(size_t(m.w) * size_t(m.h) * 3);
  for (size_t i = 0; i < size_t(m.w) * size_t(m.h); i++) for (size_t c = 0; c < 3; c++) b[3 * i + c] = char(rgbx[4 * i + c]);
  f.write(b.data(), long(b.size()));
}

FILE *info = stdout;   // stderr when the pictures go to stdout

void report(const Stats &s, double wall, bool all) {
  const double sec = double(s.samples) / s.rate, k = 1000 / sec;
  fprintf(info, "signal %.1f ms, rate %.6f MS/s (%llu corrections), %s, carrier %+.0f Hz, clock %+.1f ppm, evm %.1f dB, snr %.1f dB, pictures %llu, frames %llu, dropped %llu, blocks dropped %llu, frames overrun %llu, not samples %llu, rms of Q %.0f, first words wrong %.2f %% (est.), wall %.1f ms\n",
         sec * 1e3, s.rate / 1e6, (unsigned long long)s.rate_steps, s.st.locked ? "locked" : "NO LOCK", s.st.carrier_hz, s.st.clock_ppm, s.st.evm_db, double(s.st.ant_snr_db[0]), (unsigned long long)s.pictures,
         (unsigned long long)s.st.frames, (unsigned long long)s.st.dropped, (unsigned long long)s.dropped_blocks, (unsigned long long)s.skipped_frames, (unsigned long long)s.dirt, s.level, s.first_wrong * 100, wall * 1e3);
  if (s.judged) fprintf(info, "mode %s, blocks received badly %.3f %%\n", s.st.mode->name, 100 * double(s.bad) / double(s.judged));
  if (!s.gaps.empty()) {
    double m = 0, q = 0, lo = 1e9, hi = -1e9;
    for (auto [t, u] : s.gaps) m += u - t, q += (u - t) * (u - t), lo = std::min(lo, u - t), hi = std::max(hi, u - t);
    const double n = double(s.gaps.size());
    m /= n;
    fprintf(info, "gaps %zu: measured minus told, samples: mean %+.2f, spread %.2f, from %+.2f to %+.2f\n", s.gaps.size(), m, std::sqrt(std::max(0.0, q / n - m * m)), lo, hi);
  }
  if (!all) return;
  fprintf(info, "ms of CPU per second of signal:\n  stages (input thread):  copy %.1f  unpack + DC %.1f  resample %.1f  gap alignment %.1f  (rate measuring, once: %.1f ms)\n", s.copy * k, s.unpack * k, s.resample * k, s.align * k, s.measure * 1e3);
  if (s.sync > 0) fprintf(info, "  stages (the rest):      sync + FFT %.1f  equalize %.1f  blocks + colour %.1f   sum of all %.1f\n", s.sync * k, s.equalize * k, s.blocks * k, (s.copy + s.unpack + s.resample + s.align + s.sync + s.equalize + s.blocks) * k);
  if (s.th_sync > 0) fprintf(info, "  threads:                unpack %.1f  resample %.1f  sync %.1f  equalize %.1f  blocks %.1f + %.1f   sum %.1f\n", s.th_unpack * k, (s.th_input - s.measure) * k, s.th_sync * k, s.th_equalize * k, s.th_blocks[0] * k, s.th_blocks[1] * k,
                            (s.th_unpack + s.th_input - s.measure + s.th_sync + s.th_equalize + s.th_blocks[0] + s.th_blocks[1]) * k);
}

// Received pictures against the sent ones: the best match of each, in order
constexpr size_t STREAM = hdz::k720p60.stream(), ROW = hdz::k720p60.row_cells();
struct Judge {
  const Synth &syn;
  size_t next = 0, pictures = 0, unknown = 0, errors = 0, cells = 0, edge_err = 0, edge_n = 0, worst = 0, exact = 0;
  std::vector<int> got;
  std::vector<uint8_t> whole;
  explicit Judge(const Synth &s) : syn(s), got(s.cells.size()), whole(STREAM) {}
  void operator()(const uint8_t *c, size_t n, int r0, int r1) {
    for (size_t i = 0, o = size_t(r0) * ROW; i < std::min(n, size_t(r1 - r0) * ROW); i++) whole[o + i] = c[i];
    if (r1 != hdz::k720p60.rows) return;
    c = whole.data(), n = STREAM, pictures++;
    for (size_t f = next; f < syn.cells.size(); f++) {
      size_t e = 0;
      for (size_t i = 0; i < n; i += 97) e += (c[i] & 15) != syn.cells[f][i];
      if (e * 97 > n / 2) continue;
      size_t bad = 0;
      for (size_t i = 0; i < n; i++) {
        const bool b = (c[i] & 15) != syn.cells[f][i], edge = std::abs(syn.carrier[f][i]) > 420;
        bad += b, edge_err += b && edge, edge_n += edge;
      }
      if (getenv("DBG") && bad > n / 10) { printf("  bad %zu:", f); for (size_t k = 0; k < 20; k++) { size_t e = 0, m = 0; for (size_t i = n * k / 20; i < n * (k + 1) / 20; i++) e += (c[i] & 15) != syn.cells[f][i], m++; printf(" %.2f", double(e) / double(m)); } printf("\n"); }
      if (const char *w = getenv("WHERE"); w && pictures == size_t(atoi(w))) for (size_t i = 0, sy = 0; i < n; sy++) {   // share of wrong cells, a symbol a number
        size_t e = 0, m = 0;
        do e += (c[i] & 15) != syn.cells[f][i], m++, i++; while (i < n && syn.carrier[f][i] < syn.carrier[f][i - 1]);
        printf("%s%3.0f", sy % 40 ? " " : "\n", 100 * double(e) / double(m));
      }
      errors += bad, cells += n, worst = std::max(worst, bad), exact += !bad, got[f]++, next = f + 1;
      return;
    }
    unknown++;
    if (getenv("DBG")) for (size_t f = next; f < std::min(next + 3, syn.cells.size()); f++) { printf("  unknown, against %zu:", f); for (size_t k = 0; k < 20; k++) { size_t e = 0, m = 0; for (size_t i = n * k / 20; i < n * (k + 1) / 20; i++) e += (c[i] & 15) != syn.cells[f][i], m++; printf(" %.2f", double(e) / double(m)); } printf("\n"); }
  }
  void print() const {
    size_t seen = 0;
    for (int g : got) seen += g > 0;
    printf("frames sent %zu, received %zu (%zu without an error), not one of the sent %zu; cells wrong %.2e, |carrier| > 420 %.2e, worst picture %.2e\n", syn.cells.size(), seen, exact, unknown,
           cells ? double(errors) / double(cells) : 1.0, edge_n ? double(edge_err) / double(edge_n) : 1.0, double(worst) / double(STREAM));
  }
};

double wall() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool ends(const std::string &s, const char *e) { const size_t n = std::strlen(e); return s.size() >= n && !s.compare(s.size() - n, n, e); }

// Opens a recording; o.rate becomes its nominal rate if it says one
std::unique_ptr<FileSource> open_dump(const Args &a, Options &o) {
  size_t size = 0;
  if (ends(a.file, ".frames") || ends(a.file, ".json")) {
    const std::string base = a.file.substr(0, a.file.rfind('.'));
    const Recording r = read_e40(base + ".json");
    auto d = map_file(base + ".frames", size);
    if (r.rate > 0 && !a.has("rate")) o.rate = r.rate;
    else if (!a.has("rate")) throw std::runtime_error("the recording does not know its rate: --rate");
    const size_t n = std::min(size / FRAME_BYTES, 2 + size_t(r.samples) / FRAME_SAMPLES);
    fprintf(info, "%s: %.1f ms at %.4f MS/s, %zu starts, %zu stretches lost when it was made\n", base.c_str(), r.samples / o.rate * 1e3, o.rate / 1e6, r.starts.size(), r.lost.size());
    return std::make_unique<FileSource>(std::move(d), n, r.gaps(), 2, r.lost);
  }
  if (ends(a.file, ".ring")) {
    const RingFile r = read_ring(a.file.substr(0, a.file.rfind('.')) + ".txt");
    auto d = map_file(a.file, size);
    if (r.rate > 0 && !a.has("rate")) o.rate = r.rate;
    fprintf(info, "%s: %.1f ms at %.4f MS/s, %zu gaps\n", a.file.c_str(), double(size) / FRAME_BYTES * FRAME_SAMPLES / o.rate * 1e3, o.rate / 1e6, r.gaps.size());
    return std::make_unique<FileSource>(std::move(d), size / FRAME_BYTES, r.gaps, 0, FileSource::Holes{});
  }
  auto d = map_file(a.file, size);
  const int skip = int(a.num("skip", 2));
  std::string g = a.str("gaps");
  if (g.empty()) g = a.file.substr(0, a.file.rfind('.')) + ".txt";
  const Starts s = read_starts(g);
  std::vector<Gap> gaps;
  const double usual = a.num("gap-us", 1.7);   // what a restart loses (measured: pairs of them 3.1-3.6 us)
  for (size_t i = 1; i < s.at.size(); i++) {
    const double us = s.at[i].second - s.at[i - 1].second - (s.at[i].first - s.at[i - 1].first) / o.rate * 1e6;
    gaps.push_back({uint64_t(s.at[i].first), (std::abs(us - usual) < 2.6 ? usual : std::max(0.0, us)) * o.rate / 1e6});
  }
  size_t n = size / FRAME_BYTES;
  if (s.end > 0) n = std::min(n, size_t(skip) + size_t(s.end) / FRAME_SAMPLES);
  return std::make_unique<FileSource>(std::move(d), n, std::move(gaps), skip, FileSource::Holes{});
}

// Pictures to files and to stdout, as asked for
struct Out {
  const Args &a;
  int n = 0, rows = 0;
  std::vector<uint8_t> last = {};
  const hdz::Mode *mode = nullptr;
  void operator()(const uint8_t *p, const hdz::Mode &m, int r0, int r1) {
    const size_t line = size_t(m.w) * 4;
    rows += r1 - r0;
    if (a.has("ppm")) {
      if (last.empty() || mode != &m) mode = &m, last.assign(line * size_t(m.h), 0);
      std::copy(p + size_t(r0) * 8 * line, p + size_t(r1) * 8 * line, last.begin() + long(size_t(r0) * 8 * line));
      if (r1 == m.rows) write_ppm(a.str("ppm") + std::to_string(n++) + ".ppm", last.data(), m), last.clear();
    }
    if (a.has("raw") && r1 == m.rows) fwrite(p, 4, size_t(m.w) * size_t(m.h), stdout), fflush(stdout);
  }
  void end() { if (!last.empty()) write_ppm(a.str("ppm") + std::to_string(n++) + "-part.ppm", last.data(), *mode); }
};

// The OSD as text: what is no letter as #
void print_osd(const hdz::Osd &q) {
  fprintf(info, "OSD %d x %d, %llu packets, %llu damaged\n", q.cols, q.rows, (unsigned long long)q.packets, (unsigned long long)q.bad);
  for (int r = 0; r < q.rows; r++) { std::string s; for (int c = 0; c < q.cols; c++) { const int v = q.cell[r][c]; s += !v ? ' ' : v >= 32 && v < 127 ? char(v) : '#'; } if (s.find_first_not_of(' ') != s.npos) fprintf(info, "%2d |%s|\n", r, s.c_str()); }
}

int decode(const Args &a) {
  Options o = options(a);
  OsdPainter painter;
  hdz::Osd osd;
  if (a.has("osd")) { if (!painter.load(a.str("osd"))) throw std::runtime_error("not a font: " + a.str("osd")); o.osd = [&](uint8_t *p, const hdz::Mode &m, const hdz::Osd &q) { osd = q, painter.draw(q, p, m.w, m.h); }; }
  auto src = open_dump(a, o);
  Out out{a};
  const double t = wall();
  const Stats s = receive(*src, o, [&](const uint8_t *p, const hdz::Mode &m, int r0, int r1, const uint8_t *, size_t) { out(p, m, r0, r1); });
  out.end();
  report(s, wall() - t, false);
  fprintf(info, "picture rows given out: %d\n", out.rows);
  if (a.has("osd")) print_osd(osd);
  return 0;
}

int check(const Args &a) {
  const Synth syn = make_synth(spec(a));
  Judge j(syn);
  // stretches the reader was too slow for
  FileSource::Holes holes;
  const uint64_t all = syn.data.size() / FRAME_BYTES, every = uint64_t(a.num("hole-every", 0)), n = uint64_t(a.num("hole", 16384));
  for (uint64_t f = every; every && f + n < all; f += every) holes.push_back({f, f + n});
  auto keep = std::make_shared<std::vector<uint8_t>>(syn.data);
  FileSource src(std::shared_ptr<const uint8_t>(keep, keep->data()), size_t(all), syn.gaps, 0, holes);
  const double t = wall();
  const Stats s = receive(src, options(a), [&](const uint8_t *, const hdz::Mode &, int r0, int r1, const uint8_t *c, size_t n) { j(c, n, r0, r1); });
  report(s, wall() - t, false);
  printf("true rate %.6f, measured %+.2f ppm off it\n", syn.true_rate / 1e6, (s.rate / syn.true_rate - 1) * 1e6);
  if (!s.gaps.empty() && s.gaps.size() == syn.lost.size()) {
    double q = 0, w = 0;
    for (size_t i = 0; i < syn.lost.size(); i++) { const double e = s.gaps[i].second - syn.lost[i]; q += e * e, w = std::max(w, std::abs(e)); }
    printf("gap lengths used against the truth, samples: rms %.2f, worst %.2f\n", std::sqrt(q / double(syn.lost.size())), w);
  }
  j.print();
  return 0;
}

int bench(const Args &a) {
  const int rep = int(a.num("repeat", 3));
  Options o = options(a);
  o.profile = true;
  Synth syn;
  if (a.file.empty()) { SynthSpec s = spec(a); if (!a.has("frames")) s.frames = 60; syn = make_synth(s); }
  for (bool threads : {false, true}) {
    o.threads = threads;
    Stats best;
    double bt = 1e9, bw = 0;
    for (int i = 0; i < rep; i++) {
      std::unique_ptr<Source> src;
      if (a.file.empty()) src = std::make_unique<FileSource>(syn.data, syn.gaps);
      else src = open_dump(a, o);
      const double t = wall();
      const Stats s = receive(*src, o, [](const uint8_t *, const hdz::Mode &, int, int, const uint8_t *, size_t) {});
      const double w = wall() - t, c = threads ? s.th_unpack + s.th_input + s.th_sync + s.th_equalize + s.th_blocks[0] + s.th_blocks[1] : s.copy + s.unpack + s.resample + s.sync + s.equalize + s.blocks;
      if (c < bt) bt = c, best = s, bw = w;
    }
    printf(threads ? "-- five threads\n" : "-- one thread\n");
    report(best, bw, true);
  }
  return 0;
}

// A writer that puts the stream into the ring at the rate it would come
int ring(const Args &a) {
  const Synth syn = make_synth(spec(a));
  Options o = options(a);
  o.wait = false;
  Ring ring;
  const uint64_t frames = syn.data.size() / FRAME_BYTES;
  const double fr = syn.true_rate / FRAME_SAMPLES, slow = a.num("speed", 1);
  std::thread w([&] {
    const double t0 = wall();
    size_t g = 0;
    for (uint64_t at = 0; at < frames;) {
      const uint64_t to = std::min<uint64_t>(frames, uint64_t((wall() - t0) * fr * slow));
      for (; g < syn.gaps.size() && syn.gaps[g].at < to * FRAME_SAMPLES; g++) ring.gap(syn.gaps[g]);
      for (; at < to; at++) std::memcpy(&ring.mem[size_t(at % RING_FRAMES) * FRAME_BYTES], &syn.data[size_t(at) * FRAME_BYTES], FRAME_BYTES);
      ring.written.store(to, std::memory_order_release);
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    ring.end = true;
  });
  RingSource src(ring);
  Judge j(syn);
  const double stall = a.num("stall-ms", 0);
  int n = 0;
  const double t = wall();
  const Stats s = receive(src, o, [&](const uint8_t *, const hdz::Mode &, int r0, int r1, const uint8_t *c, size_t k) {
    j(c, k, r0, r1);
    if (stall > 0 && ++n == 5) std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(stall));
  });
  w.join();
  report(s, wall() - t, true);
  printf("deepest the ring ever was: %llu of %d frames\n", (unsigned long long)src.deepest(), RING_FRAMES);
  j.print();
  return 0;
}

ChipOptions chip_options(const Args &a) {
  ChipOptions c;
  if (a.has("if")) c.ifname = a.str("if");
  c.mhz = int(a.num("mhz", c.mhz)), c.ant = int(a.num("ant", c.ant)), c.limit = int(a.num("limit", c.limit)), c.ms = a.num("ms", c.ms), c.ppm = a.num("chip-ppm", c.ppm), c.settle = a.num("settle", c.settle), c.sleep_every = a.num("sleep-every", 0), c.sleep_ms = a.num("sleep-ms", 60);
  c.batch = int(a.num("batch", c.batch)), c.window = int(a.num("window", c.window)), c.threshold = int(a.num("threshold", c.threshold)), c.overlap = !a.has("no-overlap");
  const std::string g = a.str("gains");
  for (size_t i = 0; i < g.size();) { size_t k = 0; c.gains.push_back(std::stoi(g.substr(i), &k)), i += k + 1; }
  if (c.gains.size() == 7) { const std::vector<int> h = c.gains; c.gains.insert(c.gains.end(), h.begin(), h.end()); }
  // the same limits as e40.py, before the chip is asked anything
  static const int MAX[7] = {7, 7, 15, 7, 7, 15, 1};
  if (!c.gains.empty() && c.gains.size() != 14) throw std::invalid_argument("--gains: 7 or 14 numbers");
  for (size_t i = 0; i < c.gains.size(); i++) if (c.gains[i] < 0 || c.gains[i] > MAX[i % 7]) throw std::invalid_argument("--gains go up to 7,7,15,7,7,15,1");
  if (c.ant < 0 || c.ant > 1) throw std::invalid_argument("--ant 0 or 1");
  if (c.limit <= 48 || c.limit > 95) throw std::invalid_argument("--limit 49-95");
  if (c.batch < 1 || c.batch > 31 || c.window < 320 || c.window > 500 || c.threshold < 1 || c.threshold > 255) throw std::invalid_argument("--batch 1-31, --window 320-500, --threshold 1-255");
  if (c.ms < 5 || c.ms > 1700) throw std::invalid_argument("--ms 5-1700: the driver gives up at 2000");
  return c;
}

std::atomic<bool> g_stop{false};
static_assert(std::atomic<bool>::is_always_lock_free);

// Chip -> ring -> receiver. seconds: 0 = until a signal. tick: every 10 ms, true = enough
int run_live(const Args &a, Dev &dev, const PictureFn &picture, const std::function<bool()> &enough, Stats *stats = nullptr) {
  Options o = options(a);
  o.wait = false;
  Chip chip(dev, chip_options(a));
  const auto stuck = [&](const std::exception &e) { fprintf(stderr, "STOP: %s. Ask nothing more of the chip and do NOT reload the driver: restart the Switch.\n", e.what()); return 3; };
  Ring ring(a.has("save") ? 1 << 20 : 1 << 17);                    // 0.16 s in ordinary memory: what the 41 ms of the chip's buffer cannot bridge
  int code = 0;
  try {
    chip.start();
  } catch (const Stuck &e) { return stuck(e); }
  if (!a.has("rate")) o.rate = chip.rate();
  fprintf(info, "chip: %.4f MS/s, recordings of %.0f ms\n", chip.rate() / 1e6, a.num("ms", 1000));
  std::exception_ptr err;
  std::thread w([&] { try { chip.run(ring, g_stop); } catch (...) { err = std::current_exception(); } });
  std::atomic<bool> over{false};
  std::thread clock([&] { while (!over && !g_stop) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); if (enough()) g_stop = true; } });
  RingSource src(ring);
  const double t = wall();
  uint64_t was = 0;
  const ChipStats &c = chip.stats();
  const auto chip_line = [&] {
    fprintf(info, "chip: %llu recordings (%llu tries failed), %llu starts (%llu missed, %llu of them put in), stalls %llu, least lead %d | reader: overruns %llu (%llu frames), furthest behind %u of %d, longest pass %.1f ms, copying %.0f ms a second, real-time %s | most between recordings %.1f ms\n",
            (unsigned long long)c.streams, (unsigned long long)c.retries, (unsigned long long)c.starts, (unsigned long long)c.missed, (unsigned long long)c.filled, (unsigned long long)c.stalls, c.least_lead.load(), (unsigned long long)c.overruns, (unsigned long long)c.frames_lost,
            c.behind.load(), RING_FRAMES, c.longest_ms.load(), c.copy_s / std::max(wall() - t, .1) * 1e3, c.realtime ? "yes" : "NO", c.pause_ms.load());
  };
  const Stats s = receive(src, o, picture, nullptr, [&](const Stats &q) {
    fprintf(stderr, "%6.1f s  %s  %llu pictures (+%llu)  evm %.1f dB  carrier %+.1f kHz  rate %.4f  rms of Q %.0f  first words wrong %.2f %%  ring lost %llu\n", wall() - t, q.st.locked ? "locked " : "NO LOCK", (unsigned long long)q.pictures, (unsigned long long)(q.pictures - was),
            q.st.evm_db, q.st.carrier_hz / 1e3, q.rate / 1e6, q.level, q.first_wrong * 100, (unsigned long long)q.skipped_frames);
    was = q.pictures;
  });
  over = true, clock.join(), w.join();
  if (stats) *stats = s;
  report(s, wall() - t, true), chip_line();
  fprintf(info, "ring: deepest %llu of %u frames\n", (unsigned long long)src.deepest(), ring.frames);
  if (const std::string p = a.str("save"); !p.empty()) fprintf(info, "%llu frames saved as %s.ring\n", (unsigned long long)ring.save(p, chip.rate(), 1u << 20), p.c_str());
  if (err) {
    try { std::rethrow_exception(err); }
    catch (const Stuck &e) { code = stuck(e); }
  }
  return code;
}

int live(const Args &a) {
  (void)chip_options(a);                 // refuse nonsense before anything is opened
  struct sigaction s{};
  s.sa_handler = [](int) { g_stop = true; };
  for (int k : {SIGINT, SIGTERM, SIGHUP}) sigaction(k, &s, nullptr);
  signal(SIGPIPE, SIG_IGN);              // --raw into something that has ended: the chip is still to be put right
  const auto dev = open_dev(chip_options(a).ifname);
  Out out{a};
  const double sec = a.num("seconds", 0), t = wall();
  const int r = run_live(a, *dev, [&](const uint8_t *p, const hdz::Mode &m, int r0, int r1, const uint8_t *, size_t) { out(p, m, r0, r1); if (a.has("raw") && ferror(stdout)) g_stop = true; }, [&] { return sec > 0 && wall() - t > sec; });
  out.end();
  return r;
}

int fake(const Args &given) {
  Args a = given;
  a.v["settle"] = "0";
  const ChipOptions c = chip_options(a);
  const double ratio = 1.47265625;       // what the chip answers at 5658
  SynthSpec sp = spec(a);
  sp.rate = 40e6 * std::floor(ratio * 16384) / 16384 * 32 / c.limit, sp.damage = false, sp.gap_every = 0;
  if (!a.has("off")) sp.ppm = 520;
  const Synth syn = make_synth(sp);
  FakeSpec f;
  f.stall_every_ms = a.num("stall-every", 0), f.no_rate_every = int(a.num("no-rate-every", 0)), f.moved_every = int(a.num("moved-every", 0)), f.dead_at = int(a.num("dead-at", 0)), f.pause_ms = a.num("pause-ms", f.pause_ms);
  if (a.has("runs")) {
    f.runs.clear();
    for (std::string r = a.str("runs"); !r.empty();) { int x = 0, y = 0, k = 0; if (sscanf(r.c_str(), "%d-%d%n", &x, &y, &k) != 2) throw std::invalid_argument("--runs"); f.runs.push_back({x, y}), r.erase(0, size_t(k) + 1); }
  }
  FakeDev dev(syn.data, syn.true_rate, ratio, f);
  Judge j(syn);
  const double stall = a.num("stall-ms", 0);
  int n = 0;
  Stats st;
  const int r = run_live(a, dev, [&](const uint8_t *, const hdz::Mode &, int r0, int r1, const uint8_t *q, size_t k) {
    j(q, k, r0, r1);
    if (stall > 0 && ++n == 20) std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(stall));
  }, [&] { return dev.left() < .03; }, &st);
  j.print();
  // the gaps the receiver used against the stand-in's own: the first recording went to nobody, the next one's start is no gap
  size_t i = 1;
  while (i < dev.lost.size() && dev.lost[i] >= 0) i++;
  double q = 0, far = 0;
  size_t n_ = 0;
  for (size_t k = 0; k < st.gaps.size() && ++i < dev.lost.size(); k++)
    if (dev.lost[i] >= 0) { const double e = st.gaps[k].second - dev.lost[i]; q += e * e, n_++, far = std::max(far, std::abs(e)); if (std::abs(e) > 6 && getenv("V")) printf("  gap %zu: lost %.0f, told %.1f, used %.1f\n", k, dev.lost[i], st.gaps[k].first, st.gaps[k].second); }
  if (n_) printf("gap lengths used against the truth, samples: rms %.2f, worst %.2f of %zu\n", std::sqrt(q / double(n_)), far, n_);
  for (const auto &x : dev.faults) printf("FAULT: %s\n", x.c_str());
  printf("faults %zu, quiet %s, asked after its death %d, code %d\n", dev.faults.size(), dev.held ? "STILL ON" : "given back", dev.asked_after_death, r);
  return r;
}

int memtest(const Args &a) {
  const int fd = open(a.file.c_str(), O_RDWR);
  const size_t size = size_t(RING_FRAMES) * FRAME_BYTES;
  std::vector<uint8_t> b(128 * FRAME_BYTES);
  for (const bool cached : {false, true}) {      // the second one: through the cache, as chip.cpp reads it if kmod/swdma.c offers it
    void *m = fd < 0 ? MAP_FAILED : mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, cached ? off_t(size) : 0);
    if (m == MAP_FAILED && cached) { printf("through the cache: not offered by this module\n"); break; }
    if (m == MAP_FAILED) throw std::runtime_error("cannot map " + a.file);
    const double t = thread_cpu();
    for (int r = 0; r < 8; r++)
      for (size_t o = 0; o < size; o += b.size()) { const auto *p = static_cast<const uint8_t *>(m) + o; if (cached) Dev::refresh(p, b.size()); std::memcpy(b.data(), p, b.size()); __asm__ volatile("" ::: "memory"); }
    const double s = thread_cpu() - t, mb = 8 * double(size) / 1e6;
    printf("%s: %.0f MB/s; a stream of 24.8 MS/s (105.8 MB/s) takes %.0f ms of CPU a second to copy\n", cached ? "through the cache" : "directly", mb / s, 105.8 / (mb / s) * 1e3);
    munmap(m, size);
  }
  close(fd);
  return 0;
}

int synth(const Args &a) {
  const Synth s = make_synth(spec(a));
  std::ofstream(a.file, std::ios::binary).write(reinterpret_cast<const char *>(s.data.data()), long(s.data.size()));
  std::ofstream f(a.file.substr(0, a.file.rfind('.')) + ".txt");
  double t = 0;
  f << "([(0, 0)";
  uint64_t was = 0;
  for (size_t i = 0; i < s.gaps.size(); i++) t += (double(s.gaps[i].at - was) + s.lost[i]) / s.true_rate * 1e6, was = s.gaps[i].at, f << ", (" << was << ", " << std::llround(t) << ")";
  f << "], " << s.data.size() / FRAME_BYTES * FRAME_SAMPLES << ")";
  printf("%zu frames of 128 bytes, %zu gaps; decode it with --skip 0 --rate %.6f\n", s.data.size() / FRAME_BYTES, s.gaps.size(), a.num("rate", 24.8));
  return 0;
}

}  // namespace

int main(int n, char **v) try {
  const Args a = parse(n, v);
  if (a.has("raw")) info = stderr;
  if (a.mode == "decode" && !a.file.empty()) return decode(a);
  if (a.mode == "synth" && !a.file.empty()) return synth(a);
  if (a.mode == "check") return check(a);
  if (a.mode == "bench") return bench(a);
  if (a.mode == "memtest" && !a.file.empty()) return memtest(a);
  if (a.mode == "ring") return ring(a);
  if (a.mode == "live") return live(a);
  if (a.mode == "fake") return fake(a);
  fputs(USAGE, stderr);
  return 2;
} catch (const std::exception &e) {
  fprintf(stderr, "hdzrx: %s\n", e.what());
  return 1;
}
