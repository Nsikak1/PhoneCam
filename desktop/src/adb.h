#pragma once
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "protocol.h"

namespace pc {

inline std::string shq(const std::string& s) {
  std::string o = "'";
  for (char c : s) {
    if (c == '\'') o += "'\\''";
    else o += c;
  }
  return o + "'";
}

inline std::string trim(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\n')) ++i;
  return s.substr(i);
}

// What the desktop asks the phone app to do when it is launched (passed as intent extras).
struct LaunchOptions {
  std::string api;     // "", "camera1", "camera2", "auto"
  std::string camera;  // "", "back", "front"
  int bitrate_kbps = 0;
  std::string apk;     // installed from here when the app is missing
  bool install = true;
};

struct Adb {
  std::string serial;

  std::string base() const { return serial.empty() ? "adb" : "adb -s " + shq(serial); }

  int run(const std::string& args) const {
    const std::string c = base() + " " + args + " >/dev/null 2>&1";
    return std::system(c.c_str());
  }

  std::string capture(const std::string& args) const {
    const std::string c = base() + " " + args + " 2>&1";
    std::string out;
    FILE* f = popen(c.c_str(), "r");
    if (!f) return out;
    char buf[512];
    while (fgets(buf, sizeof buf, f)) out += buf;
    pclose(f);
    return out;
  }

  // Install if missing, grant permissions, wake the phone, start the app, and forward our TCP
  // port to the app's local socket. Returns false (reason in err) if the phone is not usable.
  bool prepare(int port, bool launch, const LaunchOptions& lo, std::string& err) const {
    if (trim(capture("get-state")) != "device") {
      err = "no authorised phone on adb (plug it in, enable USB debugging, accept the prompt)";
      return false;
    }
    const std::string pkg = APP_PACKAGE;
    if (launch) {
      if (capture("shell pm path " + pkg).find("package:") == std::string::npos) {
        struct stat st {};
        if (!lo.install || lo.apk.empty() || stat(lo.apk.c_str(), &st) != 0) {
          err = "PhoneCam is not installed on the phone and no APK was found (run tools/install.sh or pass --apk)";
          return false;
        }
        std::fprintf(stderr, "installing %s ...\n", lo.apk.c_str());
        if (run("install -r -g " + shq(lo.apk)) != 0) {
          err = "adb install failed";
          return false;
        }
      }
      run("shell pm grant " + pkg + " android.permission.CAMERA");
      run("shell pm grant " + pkg + " android.permission.POST_NOTIFICATIONS");  // fails harmlessly < Android 13
      run("shell input keyevent KEYCODE_WAKEUP");
      run("shell wm dismiss-keyguard");  // Android 8+; does nothing if a PIN/pattern is set
      std::string cmd = "shell am start -W -n " + pkg + "/.MainActivity";
      if (!lo.api.empty()) cmd += " --es api " + lo.api;
      if (!lo.camera.empty()) cmd += " --es camera " + lo.camera;
      if (lo.bitrate_kbps > 0) cmd += " --ei bitrate " + std::to_string(lo.bitrate_kbps);
      const std::string out = capture(cmd);
      if (out.find("Error") != std::string::npos || out.find("does not exist") != std::string::npos) {
        err = "could not start " + pkg + " (is the app installed? run tools/install.sh)";
        return false;
      }
    }
    if (run("forward tcp:" + std::to_string(port) + " localabstract:" + LOCAL_SOCKET) != 0) {
      err = "adb forward failed";
      return false;
    }
    return true;
  }
};

// Follows `adb track-devices`: every message is a full snapshot of "serial<TAB>state" lines.
// Restarts itself if the adb server goes away. Thread-safe.
class DeviceWatcher {
 public:
  ~DeviceWatcher() { stop(); }

  void start() {
    run_ = true;
    th_ = std::thread([this] { loop(); });
  }

  void stop() {
    run_ = false;
    kill_child();
    cv_.notify_all();
    if (th_.joinable()) th_.join();
  }

  // Serial of the phone to use: `want` if given and online, else the first online one.
  // Returns "" if none. *unauthorized is set if a phone is attached but not authorised.
  std::string pick(const std::string& want, bool* unauthorized = nullptr) {
    std::lock_guard<std::mutex> g(m_);
    if (unauthorized) *unauthorized = false;
    std::string first;
    for (const auto& kv : devices_) {
      if (kv.second == "device") {
        if (!want.empty() && kv.first == want) return kv.first;
        if (first.empty()) first = kv.first;
      } else if (kv.second == "unauthorized" && unauthorized) {
        *unauthorized = true;
      }
    }
    return want.empty() ? first : std::string();
  }

  bool online(const std::string& serial) {
    std::lock_guard<std::mutex> g(m_);
    auto it = devices_.find(serial);
    return it != devices_.end() && it->second == "device";
  }

  // Blocks up to ms or until the device list changes.
  void wait_change(int ms) {
    std::unique_lock<std::mutex> l(m_);
    const unsigned v = version_;
    cv_.wait_for(l, std::chrono::milliseconds(ms), [&] { return version_ != v || !run_; });
  }

  unsigned version() {
    std::lock_guard<std::mutex> g(m_);
    return version_;
  }

  // Called (on the watcher thread) whenever the snapshot changes.
  std::function<void()> on_change;

 private:
  void kill_child() {
    const pid_t p = child_.exchange(0);
    if (p > 0) kill(p, SIGTERM);
  }

  void loop() {
    while (run_) {
      int fds[2];
      if (pipe(fds) != 0) return;
      const pid_t pid = fork();
      if (pid == 0) {
        dup2(fds[1], 1);
        close(fds[0]);
        close(fds[1]);
        execlp("adb", "adb", "track-devices", static_cast<char*>(nullptr));
        _exit(127);
      }
      close(fds[1]);
      child_ = pid;
      read_stream(fds[0]);
      close(fds[0]);
      kill_child();
      waitpid(pid, nullptr, 0);
      {
        std::lock_guard<std::mutex> g(m_);
        if (!devices_.empty()) {
          devices_.clear();
          ++version_;
        }
      }
      cv_.notify_all();
      if (on_change) on_change();
      for (int i = 0; i < 20 && run_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  bool read_n(int fd, char* b, size_t n) {
    size_t got = 0;
    while (got < n) {
      ssize_t k = ::read(fd, b + got, n - got);
      if (k <= 0) return false;
      got += static_cast<size_t>(k);
    }
    return true;
  }

  void read_stream(int fd) {
    while (run_) {
      char len[5] = {0};
      if (!read_n(fd, len, 4)) return;
      const size_t n = std::strtoul(len, nullptr, 16);
      std::string body(n, '\0');
      if (n && !read_n(fd, &body[0], n)) return;
      std::map<std::string, std::string> snap;
      size_t pos = 0;
      while (pos < body.size()) {
        size_t e = body.find('\n', pos);
        if (e == std::string::npos) e = body.size();
        const std::string line = body.substr(pos, e - pos);
        pos = e + 1;
        const size_t tab = line.find('\t');
        if (tab != std::string::npos) snap[line.substr(0, tab)] = trim(line.substr(tab + 1));
      }
      {
        std::lock_guard<std::mutex> g(m_);
        if (snap == devices_) continue;
        devices_ = snap;
        ++version_;
      }
      cv_.notify_all();
      if (on_change) on_change();
    }
  }

  std::mutex m_;
  std::condition_variable cv_;
  std::map<std::string, std::string> devices_;
  unsigned version_ = 0;
  std::atomic<bool> run_{false};
  std::atomic<pid_t> child_{0};
  std::thread th_;
};

}  // namespace pc
