#include "web.h"
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <condition_variable>
#include <csignal>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <thread>
struct Web::Conn { int fd; std::mutex m; std::condition_variable cv; std::deque<std::string> out; std::shared_ptr<const Picture> pic; bool busy = false, dead = false; };
namespace {
std::mutex g_m; std::vector<std::shared_ptr<void>> g_c;
bool all(int fd, const void *p, size_t n) { auto *c = static_cast<const char *>(p); while (n) { const ssize_t k = send(fd, c, n, MSG_NOSIGNAL); if (k <= 0) return false; c += k; n -= k; } return true; }
bool get(int fd, void *p, size_t n) { auto *c = static_cast<char *>(p); while (n) { const ssize_t k = recv(fd, c, n, 0); if (k <= 0) return false; c += k; n -= k; } return true; }
bool frame(int fd, int op, const void *h, size_t hn, const void *p, size_t n) {
  uint8_t b[10] = {uint8_t(0x80 | op)}; size_t l = 2; const uint64_t t = hn + n;
  if (t < 126) b[1] = uint8_t(t); else if (t < 65536) { b[1] = 126; b[2] = t >> 8; b[3] = uint8_t(t); l = 4; } else { b[1] = 127; for (int i = 0; i < 8; i++) b[2 + i] = uint8_t(t >> (56 - 8 * i)); l = 10; }
  return all(fd, b, l) && (!hn || all(fd, h, hn)) && (!n || all(fd, p, n));
}
std::string accept_key(std::string s) {                  // base64(SHA-1(key + the RFC 6455 text))
  s += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"; uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  const uint64_t bits = s.size() * 8; s += char(0x80); while (s.size() % 64 != 56) s += char(0); for (int i = 7; i >= 0; i--) s += char(bits >> (8 * i));
  auto rol = [](uint32_t x, int n) { return x << n | x >> (32 - n); };
  for (size_t o = 0; o < s.size(); o += 64) {
    uint32_t w[80]; for (int i = 0; i < 16; i++) w[i] = uint32_t(uint8_t(s[o + 4 * i])) << 24 | uint32_t(uint8_t(s[o + 4 * i + 1])) << 16 | uint32_t(uint8_t(s[o + 4 * i + 2])) << 8 | uint8_t(s[o + 4 * i + 3]);
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) { const uint32_t f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d, k = i < 20 ? 0x5A827999 : i < 40 ? 0x6ED9EBA1 : i < 60 ? 0x8F1BBCDC : 0xCA62C1D6; const uint32_t t = rol(a, 5) + f + e + k + w[i]; e = d; d = c; c = rol(b, 30); b = a; a = t; }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
  }
  uint8_t d[21] = {}; for (int i = 0; i < 20; i++) d[i] = uint8_t(h[i / 4] >> (24 - 8 * (i % 4)));
  const char *T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; std::string r;
  for (int i = 0; i < 21; i += 3) { const uint32_t v = d[i] << 16 | d[i + 1] << 8 | d[i + 2]; r += T[v >> 18]; r += T[v >> 12 & 63]; r += T[v >> 6 & 63]; r += T[v & 63]; } r[27] = '='; return r;
}
std::string header(const std::string &r, const char *name) {
  std::string low; for (char c : r) low += char(tolower(c)); const size_t a = low.find(std::string("\r\n") + name + ":"); if (a == std::string::npos) return "";
  size_t b = r.find(':', a) + 1, e = r.find("\r\n", b); while (b < e && r[b] == ' ') b++; return r.substr(b, e - b);
}
}  // namespace
Web::Web(const std::string &dir, int port, bool lan, OnText f, std::string origin) : _dir(dir), _origin(std::move(origin)), _on(std::move(f)), _port(port) {
  const int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(uint16_t(port)); a.sin_addr.s_addr = htonl(lan ? INADDR_ANY : INADDR_LOOPBACK);
  if (bind(s, reinterpret_cast<sockaddr *>(&a), sizeof a) || listen(s, 8)) throw std::runtime_error("port " + std::to_string(port) + " is in use");
  std::thread([this, s] { for (;;) { const int c = accept4(s, nullptr, nullptr, SOCK_CLOEXEC); if (c >= 0) std::thread([this, c] { try { client(c); } catch (const std::exception &) { close(c); } }).detach(); else usleep(10000); } }).detach();
}
std::vector<std::shared_ptr<Web::Conn>> Web::list() { std::lock_guard l(g_m); std::vector<std::shared_ptr<Conn>> r; for (auto &c : g_c) r.push_back(std::static_pointer_cast<Conn>(c)); return r; }
int Web::viewers() { std::lock_guard l(g_m); return int(g_c.size()); }
void Web::text(const std::string &s) { for (auto &c : list()) { std::lock_guard l(c->m); if (c->out.size() < 64) c->out.push_back(s); c->cv.notify_one(); } }
void Web::picture(std::shared_ptr<const Picture> p) { for (auto &c : list()) { std::lock_guard l(c->m); c->pic = p; c->cv.notify_one(); } }
void Web::serve(int fd, const std::string &path) {
  std::string p = path.substr(0, path.find('?')); if (p.empty() || p == "/") p = "/index.html";
  std::ifstream f; std::error_code ec; const bool ok = p[0] == '/' && p.find("..") == std::string::npos && std::filesystem::is_regular_file(_dir + p, ec); if (ok) f.open(_dir + p, std::ios::binary);
  std::string body, st = "200 OK"; if (ok && f) body.assign(std::istreambuf_iterator<char>(f), {}); else st = "404 Not Found";
  auto ends = [&](const char *e) { return p.size() > strlen(e) && p.compare(p.size() - strlen(e), std::string::npos, e) == 0; };
  const char *t = ends(".html") ? "text/html; charset=utf-8" : ends(".js") ? "text/javascript" : ends(".css") ? "text/css" : ends(".svg") ? "image/svg+xml" : ends(".png") ? "image/png" : "application/octet-stream";
  const std::string h = "HTTP/1.1 " + st + "\r\nContent-Type: " + t + "\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n";
  all(fd, h.data(), h.size()) && all(fd, body.data(), body.size());
}
void Web::client(int fd) {
  const int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one); std::string r; char ch;
  while (r.size() < 16384 && r.find("\r\n\r\n") == std::string::npos) { if (!get(fd, &ch, 1)) { close(fd); return; } r += ch; }
  const size_t a = r.find(' '), b = r.find(' ', a + 1); const std::string path = b == std::string::npos ? "/" : r.substr(a + 1, b - a - 1), key = header(r, "sec-websocket-key");
  if (path != "/ws" || key.empty()) { serve(fd, path); shutdown(fd, SHUT_RDWR); close(fd); return; }
  const std::string org = header(r, "origin"), host = header(r, "host");   // another site's page must not drive the receiver
  if (!org.empty() && org != "http://" + host && org != _origin) { close(fd); return; }
  const std::string h = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + accept_key(key) + "\r\n\r\n"; all(fd, h.data(), h.size());
  auto c = std::make_shared<Conn>(); c->fd = fd; { std::lock_guard l(g_m); g_c.push_back(c); }
  std::thread w([c] {
    std::unique_lock l(c->m);
    for (;;) {
      c->cv.wait(l, [&] { return c->dead || !c->out.empty() || (c->pic && !c->busy); }); if (c->dead) return;
      bool ok = true;
      if (!c->out.empty()) { const std::string s = std::move(c->out.front()); c->out.pop_front(); l.unlock(); ok = frame(c->fd, 1, nullptr, 0, s.data(), s.size()); l.lock(); }
      else { auto p = std::move(c->pic); c->pic = nullptr; c->busy = true; l.unlock(); uint8_t hd[16]; const uint32_t wh[2] = {uint32_t(p->w), uint32_t(p->h)}; memcpy(hd, wh, 8); memcpy(hd + 8, &p->ms, 8); ok = frame(c->fd, 2, hd, 16, p->px.data(), p->px.size()); l.lock(); }
      if (!ok) { c->dead = true; shutdown(c->fd, SHUT_RDWR); return; }
    }
  });
  for (;;) {
    uint8_t q[2]; if (!get(fd, q, 2)) break; uint64_t n = q[1] & 127; uint8_t x[8];
    if (n == 126) { if (!get(fd, x, 2)) break; n = x[0] << 8 | x[1]; } else if (n == 127) break;
    uint8_t k[4] = {}; if ((q[1] & 128) && !get(fd, k, 4)) break;
    std::string s(n, 0); if (n && !get(fd, s.data(), n)) break; for (size_t i = 0; i < n; i++) s[i] = char(s[i] ^ k[i & 3]);
    const int op = q[0] & 15; if (op == 8) break; if (op != 1) continue;
    if (s == "ack") { acks++; std::lock_guard l(c->m); c->busy = false; c->cv.notify_one(); } else _on(s);
  }
  { std::lock_guard l(c->m); c->dead = true; c->cv.notify_one(); } shutdown(fd, SHUT_RDWR); w.join(); close(fd);
  std::lock_guard l(g_m); std::erase_if(g_c, [&](auto &p) { return p == c; });
}
