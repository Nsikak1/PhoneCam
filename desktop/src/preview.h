// Preview feed for the GUI. phonecamd renders small RGB copies of exactly what the virtual webcam
// outputs (after rotation, mirror, brightness, letterbox) and pushes them to whoever connects to the
// preview socket. Nothing is converted while nobody is connected.
//
// Wire format, per frame: "PCPV" | width(u32 BE) | height(u32 BE) | width*height*3 bytes RGB888.
#pragma once
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

extern "C" {
#include <libswscale/swscale.h>
}
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "control.h"

namespace pc {

inline std::string preview_path() {
  if (const char* e = std::getenv("PHONECAM_PREVIEW")) return e;
  return control_path() + ".preview";
}

class PreviewServer {
 public:
  ~PreviewServer() { stop(); }

  bool start() {
    path_ = preview_path();
    lfd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd_ < 0) return false;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strncpy(a.sun_path, path_.c_str(), sizeof a.sun_path - 1);
    ::unlink(path_.c_str());
    if (::bind(lfd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(lfd_, 4) != 0) {
      std::perror("preview socket");
      ::close(lfd_);
      lfd_ = -1;
      return false;
    }
    run_ = true;
    th_ = std::thread([this] { loop(); });
    return true;
  }

  void stop() {
    run_ = false;
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    for (int c : clients_) ::close(c);
    clients_.clear();
    if (lfd_ >= 0) {
      ::close(lfd_);
      ::unlink(path_.c_str());
      lfd_ = -1;
    }
  }

  bool wanted() const { return nclients_.load() > 0; }

  // yuyv: the frame that goes to the virtual webcam (ow x oh). Called from the stream thread.
  void push_yuyv(const uint8_t* yuyv, int ow, int oh) {
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
    if (now - last_ms_ < 60) return;  // about 15 fps is plenty for a preview
    last_ms_ = now;
    const int pw = ow < 480 ? ow : 480;
    const int ph = (static_cast<int>(static_cast<long>(pw) * oh / ow)) & ~1;
    sws_ = sws_getCachedContext(sws_, ow, oh, AV_PIX_FMT_YUYV422, pw, ph, AV_PIX_FMT_RGB24, SWS_FAST_BILINEAR,
                                nullptr, nullptr, nullptr);
    if (!sws_) return;
    std::vector<uint8_t> f(16 + static_cast<size_t>(pw) * ph * 3);
    std::memcpy(f.data(), "PCPV", 4);
    put32(f.data() + 4, static_cast<uint32_t>(pw));
    put32(f.data() + 8, static_cast<uint32_t>(ph));
    put32(f.data() + 12, 0);  // reserved
    const uint8_t* sd[4] = {yuyv, nullptr, nullptr, nullptr};
    int sl[4] = {ow * 2, 0, 0, 0};
    uint8_t* dd[4] = {f.data() + 16, nullptr, nullptr, nullptr};
    int dl[4] = {pw * 3, 0, 0, 0};
    sws_scale(sws_, sd, sl, 0, oh, dd, dl);
    {
      std::lock_guard<std::mutex> l(m_);
      frame_.swap(f);
      fresh_ = true;
    }
    cv_.notify_one();
  }

 private:
  static void put32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v);
  }

  void loop() {
    while (run_) {
      pollfd pf{lfd_, POLLIN, 0};
      if (::poll(&pf, 1, 0) > 0) {
        const int c = ::accept(lfd_, nullptr, nullptr);
        if (c >= 0) {
          timeval tv{0, 400000};  // a stuck viewer must not stall us for long
          setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
          clients_.push_back(c);
          nclients_ = static_cast<int>(clients_.size());
        }
      }
      std::vector<uint8_t> f;
      {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait_for(l, std::chrono::milliseconds(50), [this] { return fresh_ || !run_; });
        if (!fresh_) continue;
        f = frame_;
        fresh_ = false;
      }
      for (size_t i = 0; i < clients_.size();) {
        if (send_all(clients_[i], f)) {
          ++i;
        } else {
          ::close(clients_[i]);
          clients_.erase(clients_.begin() + static_cast<long>(i));
        }
      }
      nclients_ = static_cast<int>(clients_.size());
    }
  }

  static bool send_all(int fd, const std::vector<uint8_t>& f) {
    size_t off = 0;
    while (off < f.size()) {
      const ssize_t k = ::send(fd, f.data() + off, f.size() - off, MSG_NOSIGNAL);
      if (k <= 0) return false;
      off += static_cast<size_t>(k);
    }
    return true;
  }

  std::string path_;
  int lfd_ = -1;
  std::vector<int> clients_;  // only touched by the preview thread
  std::atomic<int> nclients_{0};
  std::atomic<bool> run_{false};
  std::thread th_;
  std::mutex m_;
  std::condition_variable cv_;
  std::vector<uint8_t> frame_;
  bool fresh_ = false;
  int64_t last_ms_ = 0;
  SwsContext* sws_ = nullptr;
};

}  // namespace pc
