#pragma once
#include <cstdio>
#include <cstdlib>
#include <string>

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

  // Wake the phone, grant the camera permission, start the app and forward our TCP port to
  // the app's local socket. Returns false (with a reason in err) if the phone is not usable.
  bool prepare(int port, bool launch, std::string& err) const {
    if (trim(capture("get-state")) != "device") {
      err = "no authorised phone on adb (plug it in, enable USB debugging, accept the prompt)";
      return false;
    }
    const std::string pkg = APP_PACKAGE;
    if (launch) {
      run("shell pm grant " + pkg + " android.permission.CAMERA");
      run("shell input keyevent KEYCODE_WAKEUP");
      const std::string out = capture("shell am start -n " + pkg + "/.MainActivity");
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

}  // namespace pc
