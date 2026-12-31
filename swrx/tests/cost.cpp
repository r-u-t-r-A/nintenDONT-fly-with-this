// cost IFACE MHZ: where the time of a piece goes, request by request.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <string>
#include <vector>
#include <complex>
#include <cstring>
#include <sstream>
#include <stdexcept>
#define private public
#include "chip.h"
#undef private
#pragma pack(push, 1)
struct Q { uint32_t key = 0x35565046, start = 0, count = 20400; uint16_t timeout = 400, core = 0, r19f = 0x40, r467 = 1, r474 = 0, r178 = 0, flags = 1; uint8_t gains[14] = {}; uint32_t rstart = 0; uint16_t n = 0; uint8_t step = 1, shift = 4; uint32_t when = 0; uint8_t cap = 0, at = 0, slow = 4, limit = 95; };
#pragma pack(pop)
int main(int c, char **v) {
  if (c < 3) return 1; Chip ch(v[1]); ch.prepare(); if (!ch.tune(atoi(v[2]))) return 1;
  auto go = [&](const char *name, Q q, size_t out) { std::vector<double> d; int bad = 0; uint32_t us = 0; for (int i = 0; i < 300; i++) { const double a = now_s(); const auto r = ch.io(0x717, &q, sizeof q, out); d.push_back((now_s() - a) * 1e3); uint32_t w[8]; memcpy(w, r.data(), 32); bad += w[1] != 0; us = w[3] - w[2]; } std::sort(d.begin(), d.end()); printf("%-44s p10 %.3f  p50 %.3f  p90 %.3f ms  bad %d  chip capture %u us\n", name, d[30], d[150], d[270], bad, us); };
  Q q; q.n = 1; go("read 1, small reply", q, 34); go("read 1, 8 KB reply", q, 8192); q.n = 1020; go("read 1020", q, 2072); q.n = 2040; go("read 2040", q, 4112); q.n = 4080; go("read 4080", q, 8192);
  q.step = 3; go("read 4080 as pairs", q, 8192); q.step = 1;
  q.cap = 1; q.n = 0; q.count = 200; go("capture 200, no read", q, 32); q.count = 20400; go("capture 20400, no read", q, 32); q.n = 4080; go("capture 20400, read 4080", q, 8192); q.flags = 0; q.n = 0; q.count = 200; go("capture 200, no gain override", q, 32);
  std::vector<double> d; Piece p; for (int i = 0; i < 200; i++) { const double a = now_s(); ch.capture(0, ch.rate() > 1.003 ? 19130 : 20400, 2, -1, p); d.push_back((now_s() - a) * 1e3); } std::sort(d.begin(), d.end()); printf("whole piece through Chip::capture: p50 %.2f p90 %.2f ms\n", d[100], d[180]);
  ch.tune(0); fflush(nullptr); _exit(0);
}
