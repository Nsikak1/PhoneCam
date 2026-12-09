// Wi-Fi pairing and authentication (see protocol.h for the message formats).
// Threat model: this keeps random devices on your LAN from using your camera. It does NOT
// encrypt the video, and the 6-digit pairing code can be brute-forced offline by someone who
// records the pairing exchange, so pair on a network you trust.
#pragma once
extern "C" {
#include <libavutil/hmac.h>
}
#include <sys/stat.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "net.h"
#include "protocol.h"

namespace pc {

using Digest = std::array<uint8_t, 32>;

inline Digest hmac_sha256(const uint8_t* key, size_t kl, const std::vector<uint8_t>& msg) {
  Digest out{};
  AVHMAC* h = av_hmac_alloc(AV_HMAC_SHA256);
  if (!h) return out;
  av_hmac_init(h, key, static_cast<unsigned>(kl));
  av_hmac_update(h, msg.data(), static_cast<unsigned>(msg.size()));
  av_hmac_final(h, out.data(), static_cast<unsigned>(out.size()));
  av_hmac_free(h);
  return out;
}

inline std::string to_hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; ++i) {
    s += d[p[i] >> 4];
    s += d[p[i] & 15];
  }
  return s;
}

inline bool from_hex(const std::string& s, std::vector<uint8_t>& out) {
  if (s.size() % 2) return false;
  out.clear();
  for (size_t i = 0; i < s.size(); i += 2) {
    char b[3] = {s[i], s[i + 1], 0};
    char* e = nullptr;
    long v = std::strtol(b, &e, 16);
    if (*e) return false;
    out.push_back(static_cast<uint8_t>(v));
  }
  return true;
}

inline std::string config_dir() {
  const char* x = std::getenv("XDG_CONFIG_HOME");
  const char* h = std::getenv("HOME");
  std::string base = (x && *x) ? x : (std::string(h ? h : "/tmp") + "/.config");
  mkdir(base.c_str(), 0700);
  base += "/phonecam";
  mkdir(base.c_str(), 0700);
  return base;
}

// ~/.config/phonecam/client_id (16 random bytes, made once) and pairs (phone_id secret per line).
struct PairStore {
  std::string dir = config_dir();
  std::array<uint8_t, 16> client_id{};
  std::map<std::string, std::vector<uint8_t>> secrets;  // phone_id hex -> 32-byte secret

  PairStore() {
    const std::string idf = dir + "/client_id";
    std::ifstream in(idf);
    std::string hex;
    std::vector<uint8_t> v;
    if (in >> hex && from_hex(hex, v) && v.size() == 16) {
      std::copy(v.begin(), v.end(), client_id.begin());
    } else {
      FILE* r = std::fopen("/dev/urandom", "rb");
      if (r) {
        if (std::fread(client_id.data(), 1, 16, r) != 16) client_id.fill(7);
        std::fclose(r);
      }
      std::ofstream out(idf);
      out << to_hex(client_id.data(), 16) << "\n";
      chmod(idf.c_str(), 0600);
    }
    std::ifstream pf(dir + "/pairs");
    std::string a, b;
    while (pf >> a >> b) {
      if (from_hex(b, v) && v.size() == 32) secrets[a] = v;
    }
  }

  void save() const {
    const std::string f = dir + "/pairs";
    std::ofstream out(f);
    for (const auto& kv : secrets) out << kv.first << " " << to_hex(kv.second.data(), 32) << "\n";
    chmod(f.c_str(), 0600);
  }
};

// Reads one packet (header + payload). Returns false on EOF/timeout/garbage.
inline bool read_packet(int fd, const std::atomic<bool>& stop, Header& h, std::vector<uint8_t>& payload,
                        int timeout_ms, bool* timed_out = nullptr) {
  uint8_t hdr[HEADER_SIZE];
  if (!read_exact(fd, hdr, sizeof hdr, stop, timeout_ms, timed_out)) return false;
  if (!parse_header(hdr, h) || h.length > MAX_PAYLOAD) return false;
  payload.assign(h.length, 0);
  return read_exact(fd, payload.data(), h.length, stop, timeout_ms, timed_out);
}

inline bool send_cmd(int fd, uint8_t cmd, const std::vector<uint8_t>& payload) {
  std::vector<uint8_t> b;
  b.push_back(cmd);
  b.push_back(static_cast<uint8_t>(payload.size() >> 8));
  b.push_back(static_cast<uint8_t>(payload.size() & 255));
  b.insert(b.end(), payload.begin(), payload.end());
  return write_all(fd, b.data(), b.size());
}

// Client side of the Wi-Fi handshake. pair_code empty = normal login with a saved secret.
inline bool handshake(int fd, const std::atomic<bool>& stop, PairStore& store, const std::string& pair_code,
                      std::string& err) {
  Header h;
  std::vector<uint8_t> p;
  if (!read_packet(fd, stop, h, p, 5000) || h.type != TYPE_AUTH_CHALLENGE || p.size() < 25) {
    err = "the phone did not send an auth challenge (is the app running and is this a PhoneCam port?)";
    return false;
  }
  const std::vector<uint8_t> nonce(p.begin(), p.begin() + 16);
  const std::string phone_id = to_hex(p.data() + 16, 8);
  auto build = [&](const char* tag) {
    std::vector<uint8_t> m(tag, tag + std::char_traits<char>::length(tag));
    m.insert(m.end(), nonce.begin(), nonce.end());
    m.insert(m.end(), store.client_id.begin(), store.client_id.end());
    return m;
  };
  std::vector<uint8_t> key;
  const char* tag = "auth";
  if (!pair_code.empty()) {
    key.assign(pair_code.begin(), pair_code.end());
    tag = "pair";
  } else {
    auto it = store.secrets.find(phone_id);
    if (it == store.secrets.end()) {
      err = "this phone is not paired yet: run  phonecamd pair <phone-ip>  and type the code shown on the phone";
      return false;
    }
    key = it->second;
  }
  const Digest proof = hmac_sha256(key.data(), key.size(), build(tag));
  std::vector<uint8_t> body(store.client_id.begin(), store.client_id.end());
  body.insert(body.end(), proof.begin(), proof.end());
  if (!send_cmd(fd, pair_code.empty() ? CMD_AUTH : CMD_PAIR, body)) {
    err = "connection lost during login";
    return false;
  }
  if (!read_packet(fd, stop, h, p, 5000) || h.type != TYPE_AUTH_RESULT || p.empty() || p[0] != 1) {
    err = pair_code.empty() ? "the phone rejected the login (unpair on the phone? re-run  phonecamd pair)"
                            : "wrong or expired pairing code";
    return false;
  }
  if (!pair_code.empty()) {
    const Digest secret = hmac_sha256(key.data(), key.size(), build("secret"));
    store.secrets[phone_id] = std::vector<uint8_t>(secret.begin(), secret.end());
    store.save();
  }
  return true;
}

}  // namespace pc
