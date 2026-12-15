// Phone microphone -> a Linux audio input called "PhoneCam Microphone".
//
// phonecamd loads two PulseAudio/PipeWire-pulse modules (a null sink plus a remap-source on its monitor, so
// apps list it as a real microphone) with `pactl`, then plays the phone's PCM into that sink. The modules are
// unloaded again when phonecamd exits (and re-used if a crashed run left them behind).
// Tests use a file instead of PulseAudio (--audio-file).
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "protocol.h"

#ifdef HAVE_PULSE
#include <pulse/error.h>
#include <pulse/simple.h>
#endif

namespace pc {

class VirtualMic {
 public:
  static constexpr const char* SINK = "phonecam_sink";
  static constexpr const char* SOURCE = "phonecam_mic";

  bool create() {
    if (run("command -v pactl").empty()) {
      std::fprintf(stderr, "audio: pactl not found (install pulseaudio-utils); phone audio is off\n");
      return false;
    }
    if (run("pactl info").find("Server String") == std::string::npos) {
      std::fprintf(stderr, "audio: no PulseAudio/PipeWire-pulse server reachable; phone audio is off\n");
      return false;
    }
    if (run("pactl list short sinks").find(SINK) == std::string::npos) {
      sink_mod_ = trim(run(std::string("pactl load-module module-null-sink sink_name=") + SINK +
                           " sink_properties=device.description=PhoneCam-Audio-Sink"));
      if (sink_mod_.empty()) {
        std::fprintf(stderr, "audio: could not create the virtual sink; phone audio is off\n");
        return false;
      }
    }
    if (run("pactl list short sources").find(std::string(SOURCE) + "\t") == std::string::npos) {
      src_mod_ = trim(run(std::string("pactl load-module module-remap-source master=") + SINK +
                          ".monitor source_name=" + SOURCE +
                          " source_properties=device.description=PhoneCam-Microphone"));
      if (src_mod_.empty()) {
        std::fprintf(stderr, "audio: could not create the virtual microphone; phone audio is off\n");
        destroy();
        return false;
      }
    }
    std::fprintf(stderr, "audio: virtual microphone \"PhoneCam Microphone\" ready\n");
    return true;
  }

  void destroy() {
    if (!src_mod_.empty()) run("pactl unload-module " + src_mod_);
    if (!sink_mod_.empty()) run("pactl unload-module " + sink_mod_);
    src_mod_.clear();
    sink_mod_.clear();
  }
  ~VirtualMic() { destroy(); }

 private:
  static std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
  }
  static std::string run(const std::string& cmd) {
    std::string out;
    if (FILE* p = ::popen((cmd + " 2>/dev/null").c_str(), "r")) {
      char buf[256];
      size_t k;
      while ((k = std::fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, k);
      ::pclose(p);
    }
    return out;
  }
  std::string sink_mod_, src_mod_;
};

// Takes PCM packets from the stream thread and writes them out on its own thread, so a slow audio
// server can never delay video. Keeps at most ~100 ms queued (drops the oldest) to stay in sync.
class AudioPlayer {
 public:
  ~AudioPlayer() { stop(); }

  bool start_file(const std::string& path) {
    file_ = std::fopen(path.c_str(), "wb");
    if (!file_) { std::perror("audio file"); return false; }
    launch();
    return true;
  }

  bool start_pulse() {
#ifdef HAVE_PULSE
    pa_sample_spec ss{};
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = AUDIO_RATE;
    ss.channels = 1;
    pa_buffer_attr ba{};
    ba.maxlength = static_cast<uint32_t>(-1);
    ba.tlength = AUDIO_RATE * 2 * 40 / 1000;  // 40 ms target latency
    ba.prebuf = static_cast<uint32_t>(-1);
    ba.minreq = static_cast<uint32_t>(-1);
    ba.fragsize = static_cast<uint32_t>(-1);
    int err = 0;
    pa_ = pa_simple_new(nullptr, "phonecamd", PA_STREAM_PLAYBACK, VirtualMic::SINK, "phone microphone", &ss, nullptr,
                        &ba, &err);
    if (!pa_) {
      std::fprintf(stderr, "audio: cannot open the virtual sink: %s\n", pa_strerror(err));
      return false;
    }
    launch();
    return true;
#else
    std::fprintf(stderr, "audio: this build has no PulseAudio support (install libpulse-dev and rebuild)\n");
    return false;
#endif
  }

  bool running() const { return running_; }

  void push(const uint8_t* pcm, size_t n) {
    if (!running_ || n == 0) return;
    {
      std::lock_guard<std::mutex> l(m_);
      q_.emplace_back(pcm, pcm + n);
      queued_ += n;
      while (queued_ > static_cast<size_t>(AUDIO_RATE) * 2 / 10) {  // > 100 ms
        queued_ -= q_.front().size();
        q_.pop_front();
        ++dropped_;
      }
    }
    cv_.notify_one();
  }

  size_t bytes_written() const { return written_; }
  long dropped() const { return dropped_; }

  void stop() {
    if (!running_) return;
    running_ = false;
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    if (file_) { std::fclose(file_); file_ = nullptr; }
#ifdef HAVE_PULSE
    if (pa_) { pa_simple_free(pa_); pa_ = nullptr; }
#endif
  }

 private:
  void launch() {
    running_ = true;
    th_ = std::thread([this] {
      while (true) {
        std::vector<uint8_t> p;
        {
          std::unique_lock<std::mutex> l(m_);
          cv_.wait(l, [this] { return !q_.empty() || !running_; });
          if (!running_) return;
          p = std::move(q_.front());
          q_.pop_front();
          queued_ -= p.size();
        }
        if (file_) std::fwrite(p.data(), 1, p.size(), file_);
#ifdef HAVE_PULSE
        if (pa_) {
          int err = 0;
          if (pa_simple_write(pa_, p.data(), p.size(), &err) < 0) std::fprintf(stderr, "audio write: %s\n", pa_strerror(err));
        }
#endif
        written_ += p.size();
      }
    });
  }

  std::mutex m_;
  std::condition_variable cv_;
  std::deque<std::vector<uint8_t>> q_;
  size_t queued_ = 0;
  std::atomic<size_t> written_{0};
  std::atomic<long> dropped_{0};
  std::atomic<bool> running_{false};
  std::thread th_;
  std::FILE* file_ = nullptr;
#ifdef HAVE_PULSE
  pa_simple* pa_ = nullptr;
#endif
};

}  // namespace pc
