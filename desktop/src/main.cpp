// phonecamd - receives the PhoneCam stream from the Android app (USB via adb, or Wi-Fi), decodes
// it with FFmpeg and feeds a v4l2loopback device so the phone shows up as a normal Linux webcam.
//
//   phonecamd                      watch adb, auto-install/launch the app, stream (USB)
//   phonecamd --wifi               find a paired phone with mDNS and stream over Wi-Fi
//   phonecamd pair [HOST[:PORT]]   pair with a phone (type the code shown on the phone)
//   phonecamd ctl camera toggle    talk to the running daemon (camera, torch, zoom, focus, ...)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <set>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "adb.h"
#include "auth.h"
#include "control.h"
#include "decoder.h"
#include "mdns.h"
#include "net.h"
#include "protocol.h"
#include "sink.h"

using Clock = std::chrono::steady_clock;

static std::atomic<bool> g_stop{false};  // process is quitting
static std::atomic<bool> g_paused{false};       // user paused: no launching, no streaming
static std::atomic<bool> g_launch_now{false};   // user asked to (re)launch the phone app now
static std::atomic<bool> g_drop{false};  // end the current session (quit, or the phone went away)
static void on_signal(int) {
  g_stop = true;
  g_drop = true;
}

static int64_t now_us() {
  return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}
static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

struct Options {
  std::string device = "/dev/video10";
  std::string file;       // test mode: write raw YUYV here instead of a v4l2 device
  std::string host;       // raw connection, no adb, no auth (testing)
  std::string serial;     // adb serial when several phones are attached
  std::string wifi_host;  // HOST[:PORT] for Wi-Fi, else discover with mDNS
  std::string mdns_dest;  // testing: send the mDNS query here instead of the multicast group
  pc::LaunchOptions launch_opts;
  int width = 1280, height = 720;
  int port = pc::DEFAULT_PORT;
  bool launch = true;
  std::string launch_mode = "once";  // once: start the phone app once per plug-in; always: every reconnect
  bool wifi = false;
  int abr = -1;  // -1 = auto (on for Wi-Fi), 0 off, 1 on
  int bitrate_kbps = 0, min_kbps = 600, max_kbps = 8000;
  bool once = false;
  long max_frames = 0;
};

static void usage() {
  std::fprintf(stderr,
               "phonecamd - use an Android phone as a Linux webcam\n\n"
               "  phonecamd [options]            USB: watch adb, install/launch the app, stream\n"
               "  phonecamd --wifi [options]     Wi-Fi: discover a paired phone (mDNS) and stream\n"
               "  phonecamd pair [HOST[:PORT]]   pair with a phone (prompts for the code on its screen)\n"
               "  phonecamd ctl WORDS...         control the running daemon:\n"
               "      camera front|back|toggle | torch on|off | zoom 1.0..N | focus X Y (0..1)\n"
               "      bitrate KBPS | keyframe | status\n\n"
               "options:\n"
               "  --device PATH     v4l2loopback device (default /dev/video10)\n"
               "  --size WxH        output size (default 1280x720)\n"
               "  --serial ID       adb serial, if more than one phone is attached\n"
               "  --api auto|camera1|camera2   phone camera API (default: the app decides)\n"
               "  --camera front|back          camera to start with\n"
               "  --bitrate KBPS    starting bitrate (USB default 4000, Wi-Fi default 3000)\n"
               "  --max-bitrate KBPS / --min-bitrate KBPS   limits for adaptive bitrate (8000 / 600)\n"
               "  --abr / --no-abr  adaptive bitrate (default: on for Wi-Fi, off for USB)\n"
               "  --apk PATH        APK to install when the app is missing\n"
               "  --no-install      never install the app\n"
               "  --launch once|always|never   start the phone app once per plug-in (default), on every\n"
               "                    reconnect, or never. 'once' means closing the app on the phone keeps it closed.\n"
               "  --no-launch       same as --launch never\n"
               "  --start-paused    start paused (resume with: phonecamd ctl resume)\n"
               "  --port N          TCP port (adb forward / Wi-Fi), default %d\n"
               "  --wifi-host H[:P] Wi-Fi without mDNS discovery\n"
               "  --host HOST       raw connection to HOST:PORT, no adb, no login (testing)\n"
               "  --file PATH       testing: write raw YUYV frames to PATH\n"
               "  --once            testing: exit after the first stream ends\n"
               "  --max-frames N    testing: exit after N frames\n",
               pc::DEFAULT_PORT);
}

static bool parse_args(int argc, char** argv, int first, Options& o) {
  for (int i = first; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&](std::string& out) {
      if (i + 1 >= argc) return false;
      out = argv[++i];
      return true;
    };
    std::string v;
    if (a == "--device" && next(v)) o.device = v;
    else if (a == "--file" && next(v)) o.file = v;
    else if (a == "--host" && next(v)) o.host = v;
    else if (a == "--serial" && next(v)) o.serial = v;
    else if (a == "--wifi-host" && next(v)) { o.wifi = true; o.wifi_host = v; }
    else if (a == "--mdns-dest" && next(v)) o.mdns_dest = v;
    else if (a == "--api" && next(v)) o.launch_opts.api = v;
    else if (a == "--camera" && next(v)) o.launch_opts.camera = v;
    else if (a == "--apk" && next(v)) o.launch_opts.apk = v;
    else if (a == "--port" && next(v)) o.port = std::atoi(v.c_str());
    else if (a == "--bitrate" && next(v)) o.bitrate_kbps = std::atoi(v.c_str());
    else if (a == "--max-bitrate" && next(v)) o.max_kbps = std::atoi(v.c_str());
    else if (a == "--min-bitrate" && next(v)) o.min_kbps = std::atoi(v.c_str());
    else if (a == "--max-frames" && next(v)) o.max_frames = std::atol(v.c_str());
    else if (a == "--size" && next(v)) {
      if (std::sscanf(v.c_str(), "%dx%d", &o.width, &o.height) != 2 || o.width < 16 || o.height < 16) {
        std::fprintf(stderr, "bad --size\n");
        return false;
      }
    } else if (a == "--wifi") o.wifi = true;
    else if (a == "--abr") o.abr = 1;
    else if (a == "--no-abr") o.abr = 0;
    else if (a == "--no-install") o.launch_opts.install = false;
    else if (a == "--no-launch") o.launch = false;
    else if (a == "--launch" && next(v)) {
      if (v != "once" && v != "always" && v != "never") { std::fprintf(stderr, "--launch once|always|never\n"); return false; }
      o.launch_mode = v;
      o.launch = v != "never";
    } else if (a == "--start-paused") g_paused = true;
    else if (a == "--once") o.once = true;
    else if (a == "--help" || a == "-h") { usage(); return false; }
    else { std::fprintf(stderr, "unknown or incomplete option: %s\n\n", a.c_str()); usage(); return false; }
  }
  return true;
}

// ---- state shared with the control thread ---------------------------------------------------

struct Shared {
  std::mutex m;          // guards everything below
  int fd = -1;           // current session socket (-1 = none)
  pc::Info info;
  double fps = 0, kbps = 0, delay_ms = 0;
  int bitrate_kbps = 0;
  bool streaming = false;
  std::string state = "starting";
  std::string serial;
  std::mutex send_m;     // serialises writes to the phone from several threads
} g_sh;

static void set_state(const std::string& s, const std::string& serial = "") {
  std::lock_guard<std::mutex> l(g_sh.m);
  g_sh.state = s;
  g_sh.serial = serial;
}

static bool send_to_phone(uint8_t cmd, const std::vector<uint8_t>& payload) {
  std::lock_guard<std::mutex> g(g_sh.send_m);
  int fd;
  {
    std::lock_guard<std::mutex> l(g_sh.m);
    fd = g_sh.fd;
  }
  return fd >= 0 && pc::send_cmd(fd, cmd, payload);
}

static std::vector<uint8_t> be32(uint32_t v) {
  return {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
}
static std::vector<uint8_t> be16(unsigned v) { return {uint8_t(v >> 8), uint8_t(v)}; }

static std::string handle_ctl(const std::string& line) {
  char w[5][64] = {};
  const int n = std::sscanf(line.c_str(), "%63s %63s %63s", w[0], w[1], w[2]);
  const std::string cmd = n > 0 ? w[0] : "";
  if (cmd == "pause") { g_paused = true; g_drop = true; return "ok"; }
  if (cmd == "resume") { g_paused = false; return "ok"; }
  if (cmd == "launch") {
    {
      std::lock_guard<std::mutex> l(g_sh.m);
      if (g_sh.streaming) return "ok (already streaming)";
    }
    g_launch_now = true;
    g_paused = false;
    return "ok";
  }
  if (cmd == "quit") { g_stop = true; g_drop = true; return "ok"; }
  if (cmd == "state") {
    std::lock_guard<std::mutex> l(g_sh.m);
    char b[320];
    std::snprintf(b, sizeof b,
                  "state=%s serial=%s camera=%s api=%d size=%dx%d fps=%.1f mbit=%.2f target=%d delay=%.0f caps=%d",
                  g_paused ? "paused" : g_sh.state.c_str(), g_sh.serial.empty() ? "-" : g_sh.serial.c_str(),
                  g_sh.info.front ? "front" : "back", g_sh.info.api, g_sh.info.width, g_sh.info.height, g_sh.fps,
                  g_sh.kbps / 1000.0, g_sh.bitrate_kbps, g_sh.delay_ms, g_sh.info.caps);
    return b;
  }
  {
    std::lock_guard<std::mutex> l(g_sh.m);
    if (cmd == "status") {
      if (g_paused) return "paused";
      if (!g_sh.streaming) return "waiting for a phone";
      char b[256];
      std::snprintf(b, sizeof b, "streaming | %s camera (%s) %dx%d | %.1f fps | %.2f Mbit/s | target %d kbps | delay +%.0f ms",
                    g_sh.info.front ? "front" : "back", g_sh.info.api == 2 ? "Camera2" : "Camera1",
                    g_sh.info.width, g_sh.info.height, g_sh.fps, g_sh.kbps / 1000.0, g_sh.bitrate_kbps, g_sh.delay_ms);
      return b;
    }
    if (g_sh.fd < 0) return "error: no phone connected";
  }
  bool ok = false;
  if (cmd == "camera" && n >= 2) {
    const std::string a = w[1];
    const int v = a == "back" ? 0 : a == "front" ? 1 : a == "toggle" ? 2 : -1;
    if (v < 0) return "error: camera front|back|toggle";
    ok = send_to_phone(pc::CMD_SWITCH_CAMERA, {uint8_t(v)});
  } else if (cmd == "torch" && n >= 2) {
    ok = send_to_phone(pc::CMD_SET_TORCH, {uint8_t(std::string(w[1]) == "on" ? 1 : 0)});
  } else if (cmd == "zoom" && n >= 2) {
    const double z = std::atof(w[1]);
    if (z < 1.0 || z > 20.0) return "error: zoom 1.0..20";
    ok = send_to_phone(pc::CMD_SET_ZOOM, be16(unsigned(z * 100 + 0.5)));
  } else if (cmd == "focus") {
    double x = 0, y = 0;
    if (std::sscanf(line.c_str(), "focus %lf %lf", &x, &y) != 2 || x < 0 || x > 1 || y < 0 || y > 1)
      return "error: focus X Y  (each 0..1, from the top-left of the upright picture)";
    std::vector<uint8_t> p = be16(unsigned(x * 65535));
    const auto py = be16(unsigned(y * 65535));
    p.insert(p.end(), py.begin(), py.end());
    ok = send_to_phone(pc::CMD_TAP_FOCUS, p);
  } else if (cmd == "bitrate" && n >= 2) {
    const int k = std::atoi(w[1]);
    if (k < 100 || k > 50000) return "error: bitrate 100..50000 (kbps)";
    ok = send_to_phone(pc::CMD_SET_BITRATE, be32(uint32_t(k) * 1000));
    if (ok) {
      std::lock_guard<std::mutex> l(g_sh.m);
      g_sh.bitrate_kbps = k;
    }
  } else if (cmd == "keyframe") {
    ok = send_to_phone(pc::CMD_REQUEST_KEYFRAME, {});
  } else {
    return "error: unknown command (camera, torch, zoom, focus, bitrate, keyframe, pause, resume, launch, quit, status, state)";
  }
  return ok ? "ok" : "error: could not send to the phone";
}

// ---- one stream -----------------------------------------------------------------------------

// True if an SPS NAL (type 7) appears in the first bytes of an Annex-B access unit.
static bool has_sps(const uint8_t* d, size_t n) {
  const size_t lim = n < 128 ? n : 128;
  for (size_t i = 0; i + 3 < lim; ++i) {
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1 && (d[i + 3] & 0x1F) == 7) return true;
  }
  return false;
}

// Reads one stream until it ends. Returns true if at least one INFO packet was seen.
static bool run_session(int fd, const Options& o, bool use_abr, pc::Decoder& dec, pc::Converter& conv,
                        pc::Sink& sink, std::vector<uint8_t>& yuyv, long& total_frames) {
  pc::Info info;
  bool have_info = false;
  std::vector<uint8_t> payload, joined, config;
  dec.flush();

  // "delay above best" = arrival time minus the phone's timestamp, relative to the smallest value
  // seen in the last ~10 s (not the whole session, so slow clock drift cannot inflate it).
  std::deque<int64_t> window_mins;
  int64_t cur_min = INT64_MAX;
  int64_t win_start = now_us();
  long win_frames = 0;
  size_t win_bytes = 0;
  double win_proc_ms = 0, win_delay_sum = 0, win_delay_max = 0, win_gap_max = 0;
  int64_t last_arrival = 0;

  int cur_kbps = o.bitrate_kbps > 0 ? o.bitrate_kbps : (o.wifi ? 3000 : 4000);
  int stable_windows = 0, cooldown = 0;
  {
    std::lock_guard<std::mutex> l(g_sh.m);
    g_sh.fd = fd;
    g_sh.streaming = false;
    g_sh.bitrate_kbps = cur_kbps;
  }
  if (o.wifi || o.bitrate_kbps > 0) send_to_phone(pc::CMD_SET_BITRATE, be32(uint32_t(cur_kbps) * 1000));

  pc::Header h;
  while (!g_drop) {
    bool timed_out = false;
    if (!pc::read_packet(fd, g_drop, h, payload, 5000, &timed_out)) {
      if (timed_out) std::fprintf(stderr, "no data from the phone for 5 s\n");
      break;
    }
    const int64_t arrival = now_us();
    payload.resize(h.length + AV_INPUT_BUFFER_PADDING_SIZE, 0);

    switch (h.type) {
      case pc::TYPE_INFO:
        if (pc::parse_info(payload.data(), h.length, info)) {
          have_info = true;
          std::fprintf(stderr, "phone: %dx%d @%d fps, %s camera, %s, rotation %d\n", info.width, info.height,
                       info.fps, info.front ? "front" : "back", info.api == 2 ? "Camera2" : "Camera1", info.rotation);
          window_mins.clear();  // the phone may have restarted its encoder (timestamps restart)
          cur_min = INT64_MAX;
          std::lock_guard<std::mutex> l(g_sh.m);
          g_sh.info = info;
          g_sh.streaming = true;
          g_sh.state = "streaming";
        }
        break;
      case pc::TYPE_CONFIG:
        config.assign(payload.begin(), payload.begin() + h.length);  // prepended to keyframes lacking it
        break;
      case pc::TYPE_VIDEO: {
        const int64_t delay = arrival - h.pts_us;
        cur_min = std::min(cur_min, delay);
        int64_t base = cur_min;
        for (int64_t m : window_mins) base = std::min(base, m);
        int64_t above = delay - base;
        if (above > 2000000) {  // timestamps jumped: restart the baseline
          window_mins.clear();
          cur_min = delay;
          above = 0;
        }
        const double above_ms = above / 1000.0;
        win_delay_sum += above_ms;
        win_delay_max = std::max(win_delay_max, above_ms);
        if (last_arrival) win_gap_max = std::max(win_gap_max, (arrival - last_arrival) / 1000.0);
        last_arrival = arrival;

        const uint8_t* data = payload.data();
        size_t len = h.length;
        if ((h.flags & pc::FLAG_KEY) && !config.empty() && !has_sps(data, len)) {
          joined.assign(config.begin(), config.end());
          joined.insert(joined.end(), payload.begin(), payload.begin() + h.length);
          joined.insert(joined.end(), AV_INPUT_BUFFER_PADDING_SIZE, 0);
          data = joined.data();
          len = joined.size() - AV_INPUT_BUFFER_PADDING_SIZE;
        }

        const int64_t t0 = now_us();
        dec.decode(data, len, [&](const AVFrame* f) {
          if (conv.convert(f, info.rotation, yuyv.data())) {
            if (!sink.write(yuyv.data())) std::fprintf(stderr, "sink write failed\n");
          }
          ++total_frames;
          ++win_frames;
        });
        win_proc_ms += (now_us() - t0) / 1000.0;
        win_bytes += h.length;
        break;
      }
      default:
        break;
    }

    if (o.max_frames && total_frames >= o.max_frames) {
      g_stop = true;
      break;
    }

    const int64_t now = now_us();
    if (now - win_start >= 2000000 && win_frames > 0) {
      const double secs = (now - win_start) / 1e6;
      const double fps = win_frames / secs, mbit = win_bytes * 8 / secs / 1e6;
      const double avg_delay = win_delay_sum / win_frames;
      std::fprintf(stderr,
                   "[stats] %.1f fps | %.2f Mbit/s | decode+convert %.1f ms | delay above best avg %.0f max %.0f ms"
                   " | max gap %.0f ms\n",
                   fps, mbit, win_proc_ms / win_frames, avg_delay, win_delay_max, win_gap_max);
      {
        std::lock_guard<std::mutex> l(g_sh.m);
        g_sh.fps = fps;
        g_sh.kbps = mbit * 1000;
        g_sh.delay_ms = avg_delay;
      }
      window_mins.push_back(cur_min);
      if (window_mins.size() > 5) window_mins.pop_front();
      cur_min = INT64_MAX;

      if (use_abr && info.fps > 0) {
        const bool congested = win_gap_max > 300 || avg_delay > 80 || fps < 0.8 * info.fps;
        if (cooldown > 0) --cooldown;
        if (congested && cooldown == 0) {
          const int next = std::max(o.min_kbps, cur_kbps * 7 / 10);
          if (next != cur_kbps) {
            cur_kbps = next;
            std::fprintf(stderr, "[abr] congestion (gap %.0f ms, delay %.0f ms, %.1f fps): bitrate -> %d kbps\n",
                         win_gap_max, avg_delay, fps, cur_kbps);
            send_to_phone(pc::CMD_SET_BITRATE, be32(uint32_t(cur_kbps) * 1000));
            std::lock_guard<std::mutex> l(g_sh.m);
            g_sh.bitrate_kbps = cur_kbps;
          }
          stable_windows = 0;
          cooldown = 2;
        } else if (!congested && ++stable_windows >= 5 && cur_kbps < o.max_kbps) {
          cur_kbps = std::min(o.max_kbps, cur_kbps * 11 / 10);
          std::fprintf(stderr, "[abr] stable: bitrate -> %d kbps\n", cur_kbps);
          send_to_phone(pc::CMD_SET_BITRATE, be32(uint32_t(cur_kbps) * 1000));
          stable_windows = 3;
          std::lock_guard<std::mutex> l(g_sh.m);
          g_sh.bitrate_kbps = cur_kbps;
        }
      }
      win_start = now;
      win_frames = 0;
      win_bytes = 0;
      win_proc_ms = win_delay_sum = win_delay_max = win_gap_max = 0;
    }
  }
  {
    std::lock_guard<std::mutex> l(g_sh.m);
    g_sh.fd = -1;
    g_sh.streaming = false;
  }
  return have_info;
}

// ---- finding the phone ----------------------------------------------------------------------

static bool split_host(const std::string& s, std::string& host, int& port, int def) {
  const size_t c = s.rfind(':');
  host = c == std::string::npos ? s : s.substr(0, c);
  port = c == std::string::npos ? def : std::atoi(s.c_str() + c + 1);
  return !host.empty() && port > 0;
}

static bool resolve_wifi(const Options& o, std::string& host, int& port, bool announce) {
  if (!o.wifi_host.empty()) return split_host(o.wifi_host, host, port, o.port);
  const auto found = pc::mdns_discover(1500, o.mdns_dest);
  if (found.empty()) return false;
  host = found[0].ip;
  port = found[0].port;
  if (announce) std::fprintf(stderr, "found \"%s\" at %s:%d\n", found[0].name.c_str(), host.c_str(), port);
  return true;
}

static int run_pair(int argc, char** argv) {
  Options o;
  std::string target, code;
  if (argc > 2 && argv[2][0] != '-') target = argv[2];
  if (argc > 3) code = argv[3];
  o.wifi_host = target;
  std::string host;
  int port = o.port;
  if (!resolve_wifi(o, host, port, true)) {
    std::fprintf(stderr, "no phone found. Open PhoneCam on the phone (same Wi-Fi), or pass its IP: phonecamd pair 192.168.1.50\n");
    return 1;
  }
  if (code.empty()) {
    std::fprintf(stderr, "Enter the 6-digit code shown on the phone: ");
    char buf[64] = {};
    if (!std::fgets(buf, sizeof buf, stdin)) return 1;
    code = pc::trim(buf);
  }
  pc::PairStore store;
  const int fd = pc::tcp_connect(host, port, 3000);
  if (fd < 0) {
    std::fprintf(stderr, "cannot connect to %s:%d\n", host.c_str(), port);
    return 1;
  }
  std::string err;
  const std::atomic<bool> never{false};
  const bool ok = pc::handshake(fd, never, store, code, err);
  ::close(fd);
  if (!ok) {
    std::fprintf(stderr, "pairing failed: %s\n", err.c_str());
    return 1;
  }
  std::fprintf(stderr, "paired. Now run:  phonecamd --wifi\n");
  return 0;
}

int main(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "ctl") == 0) {
    std::string line;
    for (int i = 2; i < argc; ++i) line += (i > 2 ? " " : "") + std::string(argv[i]);
    if (line.empty()) line = "status";
    return pc::control_client(line);
  }
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
  std::signal(SIGPIPE, SIG_IGN);
  if (argc >= 2 && std::strcmp(argv[1], "pair") == 0) return run_pair(argc, argv);

  Options o;
  if (!parse_args(argc, argv, 1, o)) return 2;
  const bool use_abr = o.abr == 1 || (o.abr == -1 && o.wifi);
  if (o.launch_opts.apk.empty()) o.launch_opts.apk = "app/build/outputs/apk/debug/PhoneCam-debug.apk";
  o.launch_opts.bitrate_kbps = o.bitrate_kbps;

  std::unique_ptr<pc::Sink> sink;
  if (o.file.empty()) sink = std::make_unique<pc::V4L2Sink>(o.device);
  else sink = std::make_unique<pc::FileSink>(o.file);
  if (!sink->open(o.width, o.height)) return 1;

  pc::Decoder dec;
  if (!dec.open()) return 1;
  pc::Converter conv(o.width, o.height);

  const size_t frame_bytes = static_cast<size_t>(o.width) * o.height * 2;
  std::vector<uint8_t> yuyv(frame_bytes), blank(frame_bytes);
  for (size_t i = 0; i + 3 < frame_bytes; i += 4) {  // dark grey YUYV
    blank[i] = 40; blank[i + 1] = 128; blank[i + 2] = 40; blank[i + 3] = 128;
  }
  sink->write(blank.data());  // makes the device usable by apps before any phone is connected

  pc::ControlServer ctl;
  if (!ctl.start(handle_ctl)) std::fprintf(stderr, "warning: control socket unavailable (phonecamd ctl will not work)\n");

  long total_frames = 0;
  std::string last_msg;
  int64_t last_idle = 0;
  auto idle_tick = [&] {
    const int64_t t = now_us();
    if (t - last_idle > 1000000) {
      sink->write(blank.data());
      last_idle = t;
    }
  };
  auto say_once = [&](const std::string& m) {
    if (m != last_msg) std::fprintf(stderr, "%s\n", m.c_str());
    last_msg = m;
  };
  auto finish_session = [&](int fd, bool streamed) {
    ::close(fd);
    sink->write(blank.data());
    if (streamed) std::fprintf(stderr, "stream ended (%ld frames so far); waiting for the phone...\n", total_frames);
    last_msg.clear();
  };

  if (!o.host.empty()) {  // ---- raw TCP (testing / pre-forwarded) ----
    std::string host;
    int port = o.port;
    split_host(o.host, host, port, o.port);
    std::fprintf(stderr, "waiting for a phone...\n");
    while (!g_stop) {
      if (g_paused) { set_state("paused"); idle_tick(); sleep_ms(300); continue; }
      set_state("waiting");
      int fd = pc::tcp_connect(host, port, 500);
      if (fd < 0) { idle_tick(); sleep_ms(300); continue; }
      std::fprintf(stderr, "connected to %s:%d\n", host.c_str(), port);
      g_drop = false;
      const bool streamed = run_session(fd, o, use_abr, dec, conv, *sink, yuyv, total_frames);
      finish_session(fd, streamed);
      if (o.once && streamed) break;
      if (!streamed) sleep_ms(1000);
    }
  } else if (o.wifi) {  // ---- Wi-Fi ----
    pc::PairStore store;
    std::fprintf(stderr, "looking for a paired phone on Wi-Fi...\n");
    while (!g_stop) {
      if (g_paused) { set_state("paused"); say_once("paused (resume with: phonecamd ctl resume)"); idle_tick(); sleep_ms(300); continue; }
      set_state("waiting");
      std::string host;
      int port = o.port;
      if (!resolve_wifi(o, host, port, true)) {
        say_once("no phone found yet (is PhoneCam open on the phone, same Wi-Fi?)");
        idle_tick();
        sleep_ms(1000);
        continue;
      }
      const int fd = pc::tcp_connect(host, port, 2000);
      if (fd < 0) { say_once("cannot connect to " + host); idle_tick(); sleep_ms(2000); continue; }
      std::string err;
      g_drop = false;
      if (!pc::handshake(fd, g_drop, store, "", err)) {
        say_once(err);
        ::close(fd);
        idle_tick();
        sleep_ms(3000);
        continue;
      }
      std::fprintf(stderr, "connected to %s:%d\n", host.c_str(), port);
      const bool streamed = run_session(fd, o, use_abr, dec, conv, *sink, yuyv, total_frames);
      finish_session(fd, streamed);
      if (o.once && streamed) break;
      sleep_ms(streamed ? 500 : 1500);
    }
  } else {  // ---- USB through adb ----
    pc::DeviceWatcher watcher;
    std::mutex cur_m;
    std::string cur_serial;
    watcher.on_change = [&] {
      std::lock_guard<std::mutex> l(cur_m);
      if (!cur_serial.empty() && !watcher.online(cur_serial)) g_drop = true;  // unplugged: end the session now
    };
    watcher.start();
    std::fprintf(stderr, "waiting for a phone...\n");
    std::set<std::string> launched;  // phones whose app we already started since they were plugged in
    while (!g_stop) {
      if (g_paused) {
        set_state("paused");
        say_once("paused: not launching or streaming (resume with: phonecamd ctl resume)");
        idle_tick();
        sleep_ms(300);
        continue;
      }
      for (auto it = launched.begin(); it != launched.end();) {
        if (!watcher.online(*it)) it = launched.erase(it);  // unplugged: next plug-in launches again
        else ++it;
      }
      bool unauthorized = false;
      const std::string serial = watcher.pick(o.serial, &unauthorized);
      if (serial.empty()) {
        set_state("waiting");
        say_once(unauthorized ? "phone found but not authorised: unlock it and accept the USB debugging prompt"
                              : "waiting for a phone...");
        idle_tick();
        watcher.wait_change(1000);
        continue;
      }
      const pc::Adb adb{serial};
      std::string err;
      const bool forced = g_launch_now.exchange(false);
      const bool want_launch = o.launch && (o.launch_mode == "always" || forced || !launched.count(serial));
      set_state(want_launch ? "launching" : "idle", serial);
      if (!adb.prepare(o.port, want_launch, o.launch_opts, err)) {
        set_state("error", serial);
        say_once(err);
        idle_tick();
        watcher.wait_change(1500);
        continue;
      }
      if (want_launch) launched.insert(serial);
      if (want_launch) std::fprintf(stderr, "phone %s ready, app launched, connecting\n", serial.c_str());
      else say_once("phone " + serial + ": app is not running (launch mode '" + o.launch_mode +
                    "'). Open PhoneCam on the phone, or run: phonecamd ctl launch");
      {
        std::lock_guard<std::mutex> l(cur_m);
        cur_serial = serial;
        g_drop = !watcher.online(serial);
      }
      int fd = -1;
      const auto deadline = Clock::now() + std::chrono::seconds(want_launch ? 15 : 3);
      while (!g_drop && Clock::now() < deadline) {
        fd = pc::tcp_connect("127.0.0.1", o.port, 500);
        if (fd >= 0) break;
        idle_tick();
        sleep_ms(300);
      }
      bool streamed = false;
      if (fd >= 0) {
        std::fprintf(stderr, "connected to 127.0.0.1:%d\n", o.port);
        streamed = run_session(fd, o, use_abr, dec, conv, *sink, yuyv, total_frames);
        finish_session(fd, streamed);
      }
      {
        std::lock_guard<std::mutex> l(cur_m);
        cur_serial.clear();
      }
      g_drop = g_stop.load();
      if (o.once && streamed) break;
      if (!streamed) sleep_ms(want_launch ? 1000 : 2000);  // adb forward accepts even before the app listens; back off
    }
    watcher.stop();
  }
  ctl.stop();
  std::fprintf(stderr, "bye (%ld frames)\n", total_frames);
  return 0;
}
