// A small HTTP + WebSocket server for the page: static files, and one socket (/ws) per viewer. Text in both directions, pictures out.
#pragma once
#include <functional>
#include <memory>
#include <atomic>
#include <string>
#include <vector>
struct Picture { int w = 0, h = 0; double ms = 0; std::vector<uint8_t> px; };
class Web {
 public:
  using OnText = std::function<void(const std::string &)>;
  Web(const std::string &dir, int port, bool lan, OnText f, std::string origin = "");   // origin: one more page that may drive the receiver, besides our own
  void text(const std::string &s);                       // to every viewer
  void picture(std::shared_ptr<const Picture> p);        // to viewers that have acknowledged the one before
  int viewers();
  std::atomic<int> acks{0};                // pictures the viewers have painted
 private:
  void client(int fd); void serve(int fd, const std::string &path);
  struct Conn; std::vector<std::shared_ptr<Conn>> list();
  std::string _dir, _origin; OnText _on; int _port;
};
