// Minimal mDNS client: finds phones advertising _phonecam._tcp (the app registers it with
// Android's NsdManager). Sends one legacy-unicast query (source port != 5353), so replies come
// straight back to us and we never fight avahi for port 5353.
#pragma once
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "protocol.h"

namespace pc {

struct Found {
  std::string name, ip;
  int port = 0;
};

namespace dns {

inline bool name(const uint8_t* b, size_t n, size_t& pos, std::string& out) {
  size_t p = pos;
  bool jumped = false;
  int hops = 0;
  out.clear();
  while (true) {
    if (p >= n || ++hops > 64) return false;
    const uint8_t l = b[p];
    if (l == 0) {
      if (!jumped) pos = p + 1;
      return true;
    }
    if ((l & 0xC0) == 0xC0) {
      if (p + 1 >= n) return false;
      const size_t off = static_cast<size_t>((l & 0x3F) << 8) | b[p + 1];
      if (!jumped) pos = p + 2;
      jumped = true;
      p = off;
      continue;
    }
    if (p + 1 + l > n) return false;
    if (!out.empty()) out += '.';
    out.append(reinterpret_cast<const char*>(b + p + 1), l);
    p += 1 + l;
  }
}

inline std::vector<uint8_t> query(const std::string& service) {
  std::vector<uint8_t> q(12, 0);
  q[5] = 1;  // one question
  size_t s = 0;
  while (s <= service.size()) {
    size_t e = service.find('.', s);
    if (e == std::string::npos) e = service.size();
    q.push_back(static_cast<uint8_t>(e - s));
    q.insert(q.end(), service.begin() + static_cast<long>(s), service.begin() + static_cast<long>(e));
    s = e + 1;
  }
  q.push_back(0);
  q.insert(q.end(), {0, 12, 0, 1});  // PTR, IN
  return q;
}

// Adds what one response tells us to the tables.
inline void parse(const uint8_t* b, size_t n, const std::string& from_ip, const std::string& service,
                  std::vector<std::string>& ptrs, std::map<std::string, std::pair<int, std::string>>& srv,
                  std::map<std::string, std::string>& a) {
  if (n < 12) return;
  size_t pos = 12;
  std::string nm;
  for (int i = 0, qd = rd16(b + 4); i < qd; ++i) {
    if (!name(b, n, pos, nm) || pos + 4 > n) return;
    pos += 4;
  }
  const int total = rd16(b + 6) + rd16(b + 8) + rd16(b + 10);
  for (int i = 0; i < total; ++i) {
    if (!name(b, n, pos, nm) || pos + 10 > n) return;
    const int type = rd16(b + pos);
    const size_t rdlen = rd16(b + pos + 8);
    pos += 10;
    if (pos + rdlen > n) return;
    size_t rp = pos;
    if (type == 12 && nm == service) {
      std::string target;
      if (name(b, n, rp, target)) ptrs.push_back(target);
    } else if (type == 33 && rdlen >= 7) {
      std::string target;
      size_t tp = pos + 6;
      if (name(b, n, tp, target)) srv[nm] = {rd16(b + pos + 4), target};
    } else if (type == 1 && rdlen == 4) {
      char ip[32];
      std::snprintf(ip, sizeof ip, "%u.%u.%u.%u", b[pos], b[pos + 1], b[pos + 2], b[pos + 3]);
      a[nm] = ip;
    }
    pos += rdlen;
  }
  (void)from_ip;
}

}  // namespace dns

// dest "ip:port" overrides the multicast group (used by the tests).
inline std::vector<Found> mdns_discover(int wait_ms, const std::string& dest = "") {
  std::vector<Found> out;
  const int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0) return out;
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(5353);
  inet_pton(AF_INET, "224.0.0.251", &to.sin_addr);
  if (!dest.empty()) {
    const size_t c = dest.find(':');
    inet_pton(AF_INET, dest.substr(0, c).c_str(), &to.sin_addr);
    if (c != std::string::npos) to.sin_port = htons(static_cast<uint16_t>(std::atoi(dest.c_str() + c + 1)));
  }
  unsigned char ttl = 255;
  setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
  const std::string svc = MDNS_SERVICE;
  const auto q = dns::query(svc);
  sendto(fd, q.data(), q.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof to);

  std::vector<std::string> ptrs;
  std::map<std::string, std::pair<int, std::string>> srv;
  std::map<std::string, std::string> a;
  std::map<std::string, std::string> from;  // instance -> sender ip, fallback if no A record
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
  uint8_t buf[2048];
  while (true) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
    if (left <= 0) break;
    pollfd pf{fd, POLLIN, 0};
    if (poll(&pf, 1, static_cast<int>(left)) <= 0) break;
    sockaddr_in src{};
    socklen_t sl = sizeof src;
    const ssize_t k = recvfrom(fd, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&src), &sl);
    if (k <= 0) continue;
    char ip[32];
    inet_ntop(AF_INET, &src.sin_addr, ip, sizeof ip);
    const size_t before = ptrs.size();
    dns::parse(buf, static_cast<size_t>(k), ip, svc, ptrs, srv, a);
    for (size_t i = before; i < ptrs.size(); ++i) from[ptrs[i]] = ip;
    if (!ptrs.empty() && !srv.empty()) break;
  }
  close(fd);
  for (const auto& inst : ptrs) {
    auto it = srv.find(inst);
    if (it == srv.end()) continue;
    Found f;
    f.name = inst.substr(0, inst.find('.'));
    f.port = it->second.first;
    auto ai = a.find(it->second.second);
    f.ip = ai != a.end() ? ai->second : from[inst];
    out.push_back(f);
  }
  return out;
}

}  // namespace pc
