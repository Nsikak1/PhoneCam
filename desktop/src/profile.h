// Per-phone profiles: ~/.config/phonecam/profiles/<phone id>.conf, plain "key=value" lines.
// The phone reports a stable id and its model name (DEVICE packet); settings changed with
// `phonecamd ctl ...` are saved to that phone's profile and re-applied on the next connection.
#pragma once
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>

namespace pc {

class ProfileStore {
 public:
  static std::string dir() {
    namespace fs = std::filesystem;
    if (const char* e = std::getenv("PHONECAM_CONFIG_DIR")) return std::string(e) + "/profiles";
    if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) return std::string(x) + "/phonecam/profiles";
    const char* h = std::getenv("HOME");
    return std::string(h && *h ? h : "/tmp") + "/.config/phonecam/profiles";
  }

  void enable(bool on) { enabled_ = on; }

  // Loads (or starts) the profile for this phone. Returns the stored values.
  std::map<std::string, std::string> select(const std::string& id, const std::string& model) {
    std::lock_guard<std::mutex> l(m_);
    id_ = sanitize(id);
    model_ = model;
    vals_.clear();
    if (!enabled_ || id_.empty()) return vals_;
    std::ifstream in(path());
    std::string line;
    while (std::getline(in, line)) {
      const size_t eq = line.find('=');
      if (eq == std::string::npos || line[0] == '#') continue;
      vals_[line.substr(0, eq)] = line.substr(eq + 1);
    }
    if (!model_.empty() && !vals_.count("name")) vals_["name"] = model_;
    return vals_;
  }

  void clear_selection() {
    std::lock_guard<std::mutex> l(m_);
    id_.clear();
    model_.clear();
    vals_.clear();
  }

  bool active() const {
    std::lock_guard<std::mutex> l(m_);
    return enabled_ && !id_.empty();
  }
  std::string id() const { std::lock_guard<std::mutex> l(m_); return id_; }
  std::string model() const { std::lock_guard<std::mutex> l(m_); return model_; }
  std::string file() const { std::lock_guard<std::mutex> l(m_); return path(); }

  std::string get(const std::string& k, const std::string& def = "") const {
    std::lock_guard<std::mutex> l(m_);
    auto it = vals_.find(k);
    return it == vals_.end() ? def : it->second;
  }

  std::map<std::string, std::string> values() const {
    std::lock_guard<std::mutex> l(m_);
    return vals_;
  }

  // Remember a setting for the active phone (no-op when no phone is known yet).
  void set(const std::string& k, const std::string& v) {
    std::lock_guard<std::mutex> l(m_);
    if (!enabled_ || id_.empty()) return;
    auto it = vals_.find(k);
    if (it != vals_.end() && it->second == v) return;
    vals_[k] = v;
    save_locked();
  }

 private:
  static std::string sanitize(const std::string& s) {
    std::string o;
    for (char c : s) o += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') ? c : '_';
    if (o.size() > 64) o.resize(64);
    return o;
  }
  std::string path() const { return dir() + "/" + id_ + ".conf"; }

  void save_locked() {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(dir(), ec);
    const std::string tmp = path() + ".tmp";
    {
      std::ofstream out(tmp, std::ios::trunc);
      out << "# PhoneCam profile for " << (model_.empty() ? id_ : model_) << "\n";
      for (const auto& kv : vals_) out << kv.first << "=" << kv.second << "\n";
    }
    fs::rename(tmp, path(), ec);
    if (ec) std::fprintf(stderr, "cannot save profile %s: %s\n", path().c_str(), ec.message().c_str());
  }

  mutable std::mutex m_;
  bool enabled_ = true;
  std::string id_, model_;
  std::map<std::string, std::string> vals_;
};

}  // namespace pc
