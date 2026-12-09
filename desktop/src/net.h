#pragma once
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <string>

namespace pc {

// Connect with a timeout. Returns a blocking socket with TCP_NODELAY, or -1.
inline int tcp_connect(const std::string& host, int port, int timeout_ms) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  const std::string p = std::to_string(port);
  if (getaddrinfo(host.c_str(), p.c_str(), &hints, &res) != 0) return -1;
  int fd = -1;
  for (addrinfo* a = res; a != nullptr && fd < 0; a = a->ai_next) {
    int s = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (s < 0) continue;
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    int r = ::connect(s, a->ai_addr, a->ai_addrlen);
    if (r < 0 && errno == EINPROGRESS) {
      pollfd pf{s, POLLOUT, 0};
      if (poll(&pf, 1, timeout_ms) == 1) {
        int err = 0;
        socklen_t len = sizeof err;
        getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len);
        r = err == 0 ? 0 : -1;
      } else {
        r = -1;
      }
    }
    if (r == 0) {
      fcntl(s, F_SETFL, fl);
      int one = 1;
      setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
      fd = s;
    } else {
      ::close(s);
    }
  }
  freeaddrinfo(res);
  return fd;
}

// Read exactly n bytes. Returns false on EOF/error/stop, or when no byte arrives for
// idle_timeout_ms (then *timed_out is set). idle_timeout_ms <= 0 waits forever.
inline bool read_exact(int fd, uint8_t* buf, size_t n, const std::atomic<bool>& stop,
                       int idle_timeout_ms = 0, bool* timed_out = nullptr) {
  size_t got = 0;
  int idle = 0;
  while (got < n) {
    if (stop.load()) return false;
    pollfd pf{fd, POLLIN, 0};
    int r = poll(&pf, 1, 100);
    if (r < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (r == 0) {
      idle += 100;
      if (idle_timeout_ms > 0 && idle >= idle_timeout_ms) {
        if (timed_out) *timed_out = true;
        return false;
      }
      continue;
    }
    ssize_t k = ::recv(fd, buf + got, n - got, 0);
    if (k > 0) {
      got += static_cast<size_t>(k);
      idle = 0;
    } else if (k == 0) {
      return false;
    } else if (errno != EINTR && errno != EAGAIN) {
      return false;
    }
  }
  return true;
}

inline bool write_all(int fd, const uint8_t* buf, size_t n) {
  size_t sent = 0;
  while (sent < n) {
    ssize_t k = ::send(fd, buf + sent, n - sent, MSG_NOSIGNAL);
    if (k > 0) sent += static_cast<size_t>(k);
    else if (k < 0 && errno != EINTR) return false;
  }
  return true;
}

}  // namespace pc
