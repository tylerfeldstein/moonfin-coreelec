// SPDX-License-Identifier: GPL-2.0-or-later
//
// A tiny HTTP/1.1 server on 127.0.0.1 for the tests: serves one file from
// memory with Range support, like Jellyfin's static stream, and answers 401
// unless the request carries the expected header. One thread per
// connection (libavformat opens a second connection for a seek while the
// first one still has body to send), Connection: close.
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class TestHttpServer {
 public:
  TestHttpServer(std::vector<uint8_t> body, std::string header_name, std::string header_value)
      : body_(std::move(body)), hname_(lower(header_name)), hvalue_(std::move(header_value))
  {
    fd_ = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    bind(fd_, reinterpret_cast<sockaddr *>(&a), sizeof(a));
    socklen_t len = sizeof(a);
    getsockname(fd_, reinterpret_cast<sockaddr *>(&a), &len);
    port_ = ntohs(a.sin_port);
    listen(fd_, 8);
    thread_ = std::thread([this] { loop(); });
  }

  ~TestHttpServer()
  {
    stop_ = true;
    shutdown(fd_, SHUT_RDWR);
    close(fd_);
    if (thread_.joinable())
      thread_.join();
    {
      std::lock_guard<std::mutex> l(m_);
      for (int c : clients_)
        shutdown(c, SHUT_RDWR);
    }
    for (std::thread &t : workers_)
      if (t.joinable())
        t.join();
  }

  int port() const { return port_; }
  int requests() const { return requests_; }
  int unauthorized() const { return unauthorized_; }
  int ranged() const { return ranged_; }

 private:
  static std::string lower(std::string s)
  {
    for (char &c : s)
      c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
  }

  void loop()
  {
    while (!stop_) {
      pollfd p{fd_, POLLIN, 0};
      if (poll(&p, 1, 100) <= 0)
        continue;
      int c = accept(fd_, nullptr, nullptr);
      if (c < 0)
        continue;
      std::lock_guard<std::mutex> l(m_);
      clients_.push_back(c);
      workers_.emplace_back([this, c] {
        serve(c);
        std::lock_guard<std::mutex> l2(m_);
        for (size_t i = 0; i < clients_.size(); i++)
          if (clients_[i] == c) {
            clients_.erase(clients_.begin() + static_cast<long>(i));
            break;
          }
        close(c);
      });
    }
  }

  void serve(int c)
  {
    std::string req;
    char buf[4096];
    while (req.find("\r\n\r\n") == std::string::npos) {
      pollfd p{c, POLLIN, 0};
      if (poll(&p, 1, 2000) <= 0)
        return;
      ssize_t n = recv(c, buf, sizeof(buf), 0);
      if (n <= 0)
        return;
      req.append(buf, static_cast<size_t>(n));
    }
    requests_++;
    std::string low = lower(req);
    bool auth = low.find("\r\n" + hname_ + ": " + lower(hvalue_) + "\r\n") != std::string::npos;
    if (!auth) {
      unauthorized_++;
      send_all(c, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
      return;
    }
    size_t start = 0, end = body_.size() - 1;
    bool range = false;
    size_t r = low.find("\r\nrange: bytes=");
    if (r != std::string::npos) {
      range = true;
      ranged_++;
      unsigned long long a = 0, b = 0;
      int k = sscanf(low.c_str() + r + 15, "%llu-%llu", &a, &b);
      start = static_cast<size_t>(a);
      if (k == 2 && b < body_.size())
        end = static_cast<size_t>(b);
      if (start >= body_.size()) {
        send_all(c, "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        return;
      }
    }
    size_t len = end - start + 1;
    std::string h = range ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";
    h += "Content-Type: video/x-matroska\r\nAccept-Ranges: bytes\r\nConnection: close\r\n";
    h += "Content-Length: " + std::to_string(len) + "\r\n";
    if (range)
      h += "Content-Range: bytes " + std::to_string(start) + "-" + std::to_string(end) + "/" +
           std::to_string(body_.size()) + "\r\n";
    h += "\r\n";
    if (!send_all(c, h))
      return;
    send_all(c, reinterpret_cast<const char *>(body_.data() + start), len);
  }

  bool send_all(int c, const std::string &s) { return send_all(c, s.data(), s.size()); }

  bool send_all(int c, const char *d, size_t size)
  {
    size_t off = 0;
    while (off < size && !stop_) {
      ssize_t n = send(c, d + off, size - off, MSG_NOSIGNAL);
      if (n <= 0)
        return false;
      off += static_cast<size_t>(n);
    }
    return off == size;
  }

  std::vector<uint8_t> body_;
  std::string hname_, hvalue_;
  int fd_ = -1;
  int port_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<int> requests_{0}, unauthorized_{0}, ranged_{0};
  std::thread thread_;
  std::mutex m_;
  std::vector<int> clients_;
  std::vector<std::thread> workers_;
};
