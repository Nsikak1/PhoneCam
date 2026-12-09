// Tiny control channel: the running daemon listens on a unix socket; `phonecamd ctl ...` is the client.
#pragma once
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>

namespace pc {

inline std::string control_path() {
  if (const char* e = std::getenv("PHONECAM_SOCK")) return e;
  const char* x = std::getenv("XDG_RUNTIME_DIR");
  if (x && *x) return std::string(x) + "/phonecamd.sock";
  return "/tmp/phonecamd-" + std::to_string(getuid()) + ".sock";
}

class ControlServer {
 public:
  using Handler = std::function<std::string(const std::string&)>;
  ~ControlServer() { stop(); }

  bool start(Handler h) {
    handler_ = std::move(h);
    path_ = control_path();
    fd_ = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd_ < 0) return false;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::strncpy(a.sun_path, path_.c_str(), sizeof a.sun_path - 1);
    unlink(path_.c_str());
    if (bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(fd_, 4) != 0) {
      std::perror("control socket");
      close(fd_);
      fd_ = -1;
      return false;
    }
    run_ = true;
    th_ = std::thread([this] { loop(); });
    return true;
  }

  void stop() {
    run_ = false;
    if (th_.joinable()) th_.join();
    if (fd_ >= 0) {
      close(fd_);
      unlink(path_.c_str());
      fd_ = -1;
    }
  }

 private:
  void loop() {
    while (run_) {
      pollfd pf{fd_, POLLIN, 0};
      if (poll(&pf, 1, 200) <= 0) continue;
      const int c = accept(fd_, nullptr, nullptr);
      if (c < 0) continue;
      std::string line;
      char ch;
      pollfd cp{c, POLLIN, 0};
      while (line.size() < 256 && poll(&cp, 1, 500) > 0 && read(c, &ch, 1) == 1 && ch != '\n') line += ch;
      std::string reply = handler_(line) + "\n";
      if (write(c, reply.data(), reply.size()) < 0) {}
      close(c);
    }
  }

  Handler handler_;
  std::string path_;
  int fd_ = -1;
  std::atomic<bool> run_{false};
  std::thread th_;
};

// `phonecamd ctl <words...>`: returns the process exit code.
inline int control_client(const std::string& line) {
  const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un a{};
  a.sun_family = AF_UNIX;
  const std::string path = control_path();
  std::strncpy(a.sun_path, path.c_str(), sizeof a.sun_path - 1);
  if (fd < 0 || connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
    std::fprintf(stderr, "phonecamd is not running (no control socket at %s)\n", path.c_str());
    return 1;
  }
  const std::string msg = line + "\n";
  if (write(fd, msg.data(), msg.size()) < 0) return 1;
  std::string reply;
  char buf[256];
  ssize_t k;
  pollfd pf{fd, POLLIN, 0};
  while (poll(&pf, 1, 3000) > 0 && (k = read(fd, buf, sizeof buf)) > 0) reply.append(buf, static_cast<size_t>(k));
  close(fd);
  std::fputs(reply.c_str(), stdout);
  return reply.rfind("error", 0) == 0 ? 1 : 0;
}

}  // namespace pc
