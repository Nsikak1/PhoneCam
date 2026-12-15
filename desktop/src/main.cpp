// phonecamd - receives the PhoneCam stream from the Android app (USB via adb, or Wi-Fi), decodes
// it with FFmpeg and feeds a v4l2loopback device so the phone shows up as a normal Linux webcam.
//
//   phonecamd                      watch adb, auto-install/launch the app, stream (USB)
//   phonecamd --wifi               find a paired phone with mDNS and stream over Wi-Fi
//   phonecamd --auto               USB first, Wi-Fi when USB is gone, back to USB when it returns
//   phonecamd pair [HOST[:PORT]]   pair with a phone (type the code shown on the phone)
//   phonecamd ctl camera toggle    talk to the running daemon (camera, torch, zoom, mirror, ...)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "adb.h"
#include "audio.h"
#include "auth.h"
#include "control.h"
#include "decoder.h"
#include "mdns.h"
#include "net.h"
#include "preview.h"
#include "profile.h"
#include "protocol.h"
#include "sink.h"

using Clock = std::chrono::steady_clock;

static std::atomic<bool> g_stop{false};         // process is quitting
static std::atomic<bool> g_paused{false};       // user paused: no launching, no streaming
static std::atomic<bool> g_launch_now{false};   // user asked to (re)launch the phone app now
static std::atomic<bool> g_drop{false};         // end the current session (quit, or the phone went away)
static std::atomic<int64_t> g_usb_block_until_us{0};  // auto mode: do not retry USB before this time
static void on_signal(int) {
  g_stop = true;
  g_drop = true;
}

static int64_t now_us() {
  return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}
static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

enum class Mode { Usb, Wifi, Auto };

struct Options {
  std::string device = "/dev/video10";
  std::string file;       // test mode: write raw YUYV here instead of a v4l2 device
  std::string host;       // raw connection, no adb, no auth (testing)
  std::string serial;     // adb serial when several phones are attached
  std::string wifi_host;  // HOST[:PORT] for Wi-Fi, else discover with mDNS
  std::string mdns_dest;  // testing: send the mDNS query here instead of the multicast group
  std::string audio_file; // testing: write the phone's PCM audio here instead of a virtual microphone
  pc::LaunchOptions launch_opts;
  int width = 1280, height = 720;
  int port = pc::DEFAULT_PORT;
  bool launch = true;
  std::string launch_mode = "once";  // once: start the phone app once per plug-in; always: every reconnect
  Mode mode = Mode::Usb;
  int abr = -1;  // -1 = auto (on for Wi-Fi), 0 off, 1 on
  int bitrate_kbps = 0, min_kbps = 600, max_kbps = 8000;
  bool once = false;
  long max_frames = 0;
  bool audio = true;
  bool profiles = true;
  // starting values for the picture adjustments (a phone profile can override them)
  pc::Adjust adjust;
};

static void usage() {
  std::fprintf(stderr,
               "phonecamd - use an Android phone as a Linux webcam\n\n"
               "  phonecamd [options]            USB: watch adb, install/launch the app, stream\n"
               "  phonecamd --wifi [options]     Wi-Fi: discover a paired phone (mDNS) and stream\n"
               "  phonecamd --auto [options]     USB first; Wi-Fi when USB drops; back to USB when it returns\n"
               "  phonecamd pair [HOST[:PORT]]   pair with a phone (prompts for the code on its screen)\n"
               "  phonecamd ctl WORDS...         control the running daemon:\n"
               "      camera front|back|toggle | torch on|off | zoom 1.0..N | focus X Y (0..1)\n"
               "      bitrate KBPS | fps N | res 480|720|1080|WxH | keyframe | status | state | profile\n"
               "      mirror on|off | brightness -100..100 | contrast -100..100 | rotate 0|90|180|270\n"
               "      fit letterbox|stretch | ev -12..12 | ae-lock on|off | awb-lock on|off\n"
               "      audio on|off | power normal|dim|off | pause | resume | launch | quit\n\n"
               "options:\n"
               "  --device PATH     v4l2loopback device (default /dev/video10)\n"
               "  --size WxH        output size (default 1280x720; use 1920x1080 for 1080p)\n"
               "  --serial ID       adb serial, if more than one phone is attached\n"
               "  --api auto|camera1|camera2   phone camera API (default: the app decides)\n"
               "  --camera front|back          camera to start with\n"
               "  --bitrate KBPS    starting bitrate (USB default 4000, Wi-Fi default 3000)\n"
               "  --max-bitrate KBPS / --min-bitrate KBPS   limits for adaptive bitrate (8000 / 600)\n"
               "  --abr / --no-abr  adaptive bitrate (default: on for Wi-Fi, off for USB)\n"
               "  --mirror          flip the picture left-right\n"
               "  --brightness N / --contrast N   -100..100\n"
               "  --rotate N        extra clockwise rotation: 0, 90, 180, 270\n"
               "  --stretch         fill the frame instead of keeping the aspect ratio (default: black bars)\n"
               "  --no-audio        do not create the \"PhoneCam Microphone\" input\n"
               "  --no-profiles     do not load/save per-phone profiles (~/.config/phonecam/profiles)\n"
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
               "  --audio-file PATH testing: write the phone's raw PCM audio to PATH\n"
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
    else if (a == "--audio-file" && next(v)) o.audio_file = v;
    else if (a == "--host" && next(v)) o.host = v;
    else if (a == "--serial" && next(v)) o.serial = v;
    else if (a == "--wifi-host" && next(v)) { o.mode = Mode::Wifi; o.wifi_host = v; }
    else if (a == "--mdns-dest" && next(v)) o.mdns_dest = v;
    else if (a == "--api" && next(v)) o.launch_opts.api = v;
    else if (a == "--camera" && next(v)) o.launch_opts.camera = v;
    else if (a == "--apk" && next(v)) o.launch_opts.apk = v;
    else if (a == "--port" && next(v)) o.port = std::atoi(v.c_str());
    else if (a == "--bitrate" && next(v)) o.bitrate_kbps = std::atoi(v.c_str());
    else if (a == "--max-bitrate" && next(v)) o.max_kbps = std::atoi(v.c_str());
    else if (a == "--min-bitrate" && next(v)) o.min_kbps = std::atoi(v.c_str());
    else if (a == "--max-frames" && next(v)) o.max_frames = std::atol(v.c_str());
    else if (a == "--brightness" && next(v)) o.adjust.brightness = std::clamp(std::atoi(v.c_str()), -100, 100);
    else if (a == "--contrast" && next(v)) o.adjust.contrast = std::clamp(std::atoi(v.c_str()), -100, 100);
    else if (a == "--rotate" && next(v)) {
      const int r = std::atoi(v.c_str());
      if (r < 0 || r > 270 || r % 90) { std::fprintf(stderr, "--rotate 0|90|180|270\n"); return false; }
      o.adjust.user_rotation = r;
    } else if (a == "--size" && next(v)) {
      if (std::sscanf(v.c_str(), "%dx%d", &o.width, &o.height) != 2 || o.width < 16 || o.height < 16) {
        std::fprintf(stderr, "bad --size\n");
        return false;
      }
    } else if (a == "--wifi") o.mode = Mode::Wifi;
    else if (a == "--auto" || a == "--failover") o.mode = Mode::Auto;
    else if (a == "--abr") o.abr = 1;
    else if (a == "--no-abr") o.abr = 0;
    else if (a == "--mirror") o.adjust.mirror = true;
    else if (a == "--stretch") o.adjust.stretch = true;
    else if (a == "--no-audio") o.audio = false;
    else if (a == "--no-profiles") o.profiles = false;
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
  std::string transport = "-";   // usb | wifi | raw
  std::string power = "normal";
  int ev = 0;
  std::mutex send_m;     // serialises writes to the phone from several threads
} g_sh;

// Picture adjustments: written by the control thread, read by the stream thread.
struct Live {
  std::atomic<bool> mirror{false}, stretch{false};
  std::atomic<int> brightness{0}, contrast{0}, rotate{0};
} g_live;
static pc::Adjust g_defaults;               // what the command line asked for
static std::atomic<bool> g_locks_ae{false}, g_locks_awb{false};
static std::atomic<bool> g_audio_wanted{true};   // user wants the phone microphone
static std::atomic<bool> g_audio_ready{false};   // the virtual microphone exists
static pc::ProfileStore g_profile;
static pc::PreviewServer g_preview;
static pc::AudioPlayer g_audio;
static int g_out_w = 1280, g_out_h = 720;

static pc::Adjust current_adjust() {
  pc::Adjust a;
  a.user_rotation = g_live.rotate;
  a.mirror = g_live.mirror;
  a.brightness = g_live.brightness;
  a.contrast = g_live.contrast;
  a.stretch = g_live.stretch;
  return a;
}
static void reset_live_to_defaults() {
  g_live.rotate = g_defaults.user_rotation;
  g_live.mirror = g_defaults.mirror;
  g_live.brightness = g_defaults.brightness;
  g_live.contrast = g_defaults.contrast;
  g_live.stretch = g_defaults.stretch;
  g_locks_ae = g_locks_awb = false;
  g_audio_wanted = true;
}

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

static bool parse_on(const std::string& v) { return v == "on" || v == "1" || v == "true" || v == "yes"; }

static bool parse_res(const std::string& v, int& w, int& h) {
  if (v == "480") { w = 854; h = 480; return true; }
  if (v == "720") { w = 1280; h = 720; return true; }
  if (v == "1080") { w = 1920; h = 1080; return true; }
  return std::sscanf(v.c_str(), "%dx%d", &w, &h) == 2 && w >= 160 && h >= 120 && w <= 4096 && h <= 4096;
}

// Settings that live in the per-phone profile.
static bool is_local_key(const std::string& k) {
  return k == "mirror" || k == "brightness" || k == "contrast" || k == "rotate" || k == "fit";
}

// Applies one named setting. Local ones (picture adjustments) always work; the rest need a connected phone.
static std::string apply_setting(const std::string& k, const std::string& v) {
  if (k == "mirror") { g_live.mirror = parse_on(v); return "ok"; }
  if (k == "brightness" || k == "contrast") {
    char* e = nullptr;
    const long n = std::strtol(v.c_str(), &e, 10);
    if (v.empty() || *e || n < -100 || n > 100) return "error: " + k + " -100..100";
    (k == "brightness" ? g_live.brightness : g_live.contrast) = static_cast<int>(n);
    return "ok";
  }
  if (k == "rotate") {
    char* e = nullptr;
    const long n = std::strtol(v.c_str(), &e, 10);
    if (v.empty() || *e || n < 0 || n > 270 || n % 90) return "error: rotate 0|90|180|270";
    g_live.rotate = static_cast<int>(n);
    return "ok";
  }
  if (k == "fit") {
    if (v != "letterbox" && v != "stretch") return "error: fit letterbox|stretch";
    g_live.stretch = v == "stretch";
    return "ok";
  }
  if (k == "audio") {  // wanted flag is local; the phone is told when connected
    g_audio_wanted = parse_on(v);
    if (!g_audio_ready) return parse_on(v) ? "error: audio is not available (virtual microphone missing)" : "ok";
  }
  {
    std::lock_guard<std::mutex> l(g_sh.m);
    if (g_sh.fd < 0) return k == "audio" ? "ok" : "error: no phone connected";
  }
  bool ok = false;
  if (k == "camera") {
    const int c = v == "back" ? 0 : v == "front" ? 1 : v == "toggle" ? 2 : -1;
    if (c < 0) return "error: camera front|back|toggle";
    ok = send_to_phone(pc::CMD_SWITCH_CAMERA, {uint8_t(c)});
  } else if (k == "torch") {
    ok = send_to_phone(pc::CMD_SET_TORCH, {uint8_t(parse_on(v) ? 1 : 0)});
  } else if (k == "zoom") {
    const double z = std::atof(v.c_str());
    if (z < 1.0 || z > 20.0) return "error: zoom 1.0..20";
    ok = send_to_phone(pc::CMD_SET_ZOOM, be16(unsigned(z * 100 + 0.5)));
  } else if (k == "bitrate") {
    const int kb = std::atoi(v.c_str());
    if (kb < 100 || kb > 50000) return "error: bitrate 100..50000 (kbps)";
    ok = send_to_phone(pc::CMD_SET_BITRATE, be32(uint32_t(kb) * 1000));
    if (ok) {
      std::lock_guard<std::mutex> l(g_sh.m);
      g_sh.bitrate_kbps = kb;
    }
  } else if (k == "fps") {
    const int f = std::atoi(v.c_str());
    if (f < 5 || f > 60) return "error: fps 5..60";
    ok = send_to_phone(pc::CMD_SET_FPS, {uint8_t(f)});
  } else if (k == "res") {
    int w = 0, h = 0;
    if (!parse_res(v, w, h)) return "error: res 480|720|1080|WxH";
    ok = send_to_phone(pc::CMD_SET_RESOLUTION, {uint8_t(w >> 8), uint8_t(w), uint8_t(h >> 8), uint8_t(h)});
  } else if (k == "ev") {
    char* e = nullptr;
    const long n = std::strtol(v.c_str(), &e, 10);
    if (v.empty() || *e || n < -12 || n > 12) return "error: ev -12..12 (exposure steps)";
    ok = send_to_phone(pc::CMD_SET_EV, {uint8_t(static_cast<int8_t>(n))});
    if (ok) {
      std::lock_guard<std::mutex> l(g_sh.m);
      g_sh.ev = static_cast<int>(n);
    }
  } else if (k == "ae-lock" || k == "awb-lock") {
    (k == "ae-lock" ? g_locks_ae : g_locks_awb) = parse_on(v);
    ok = send_to_phone(pc::CMD_SET_LOCKS, {uint8_t((g_locks_ae ? 1 : 0) | (g_locks_awb ? 2 : 0))});
  } else if (k == "audio") {
    ok = send_to_phone(pc::CMD_SET_AUDIO, {uint8_t(parse_on(v) ? 1 : 0)});
  } else if (k == "power") {
    const int p = v == "normal" ? 0 : v == "dim" ? 1 : v == "off" ? 2 : -1;
    if (p < 0) return "error: power normal|dim|off";
    ok = send_to_phone(pc::CMD_SET_POWER, {uint8_t(p)});
    if (ok) {
      std::lock_guard<std::mutex> l(g_sh.m);
      g_sh.power = v;
    }
  } else {
    return "error: unknown setting " + k;
  }
  return ok ? "ok" : "error: could not send to the phone";
}

static bool persisted_key(const std::string& k) {
  static const std::set<std::string> keys = {"mirror", "brightness", "contrast", "rotate", "fit", "ev", "ae-lock",
                                             "awb-lock", "audio", "power", "zoom", "bitrate", "fps"};
  return keys.count(k) > 0;
}

// Applies the stored profile's picture adjustments as soon as the phone says who it is.
static void apply_profile_local() {
  reset_live_to_defaults();
  for (const auto& kv : g_profile.values())
    if (is_local_key(kv.first)) apply_setting(kv.first, kv.second);
  if (g_profile.get("audio") == "off") g_audio_wanted = false;
  if (g_profile.get("ae-lock") == "on") g_locks_ae = true;
  if (g_profile.get("awb-lock") == "on") g_locks_awb = true;
}

// ... and the phone-side ones (camera, resolution, exposure, ...) once the first INFO says what it is doing now.
static void apply_profile_phone(const pc::Info& info) {
  const auto vals = g_profile.values();
  auto want = [&](const char* k) { auto it = vals.find(k); return it == vals.end() ? std::string() : it->second; };
  const std::string cam = want("camera");
  if (!cam.empty() && cam != (info.front ? "front" : "back")) apply_setting("camera", cam);
  const std::string res = want("res");
  int w = 0, h = 0;
  if (!res.empty() && parse_res(res, w, h) && (w != info.width || h != info.height)) apply_setting("res", res);
  for (const char* k : {"zoom", "bitrate", "fps", "ev", "power"}) {
    const std::string v = want(k);
    if (!v.empty()) apply_setting(k, v);
  }
  if (g_locks_ae || g_locks_awb) {
    apply_setting("ae-lock", g_locks_ae ? "on" : "off");  // sends both bits
  }
  if (g_audio_ready) apply_setting("audio", g_audio_wanted ? "on" : "off");
}

static std::string handle_ctl(const std::string& line) {
  char w[3][64] = {};
  const int n = std::sscanf(line.c_str(), "%63s %63s %63s", w[0], w[1], w[2]);
  const std::string cmd = n > 0 ? w[0] : "";
  const std::string arg = n > 1 ? w[1] : "";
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
  if (cmd == "profile") {
    if (!g_profile.active()) return "no phone profile yet (connect a phone first)";
    std::string r = "id=" + g_profile.id() + " model=" + g_profile.model() + " file=" + g_profile.file();
    for (const auto& kv : g_profile.values()) r += " " + kv.first + "=" + kv.second;
    return r;
  }
  if (cmd == "state") {
    std::lock_guard<std::mutex> l(g_sh.m);
    std::string model = g_profile.model();
    std::replace(model.begin(), model.end(), ' ', '_');
    char b[640];
    std::snprintf(b, sizeof b,
                  "state=%s serial=%s camera=%s api=%d size=%dx%d fps=%.1f mbit=%.2f target=%d delay=%.0f caps=%d "
                  "transport=%s mirror=%d brightness=%d contrast=%d rotate=%d fit=%s ev=%d ae=%d awb=%d audio=%d "
                  "power=%s device=%s",
                  g_paused ? "paused" : g_sh.state.c_str(), g_sh.serial.empty() ? "-" : g_sh.serial.c_str(),
                  g_sh.info.front ? "front" : "back", g_sh.info.api, g_sh.info.width, g_sh.info.height, g_sh.fps,
                  g_sh.kbps / 1000.0, g_sh.bitrate_kbps, g_sh.delay_ms, g_sh.info.caps, g_sh.transport.c_str(),
                  g_live.mirror ? 1 : 0, g_live.brightness.load(), g_live.contrast.load(), g_live.rotate.load(),
                  g_live.stretch ? "stretch" : "letterbox", g_sh.ev, g_locks_ae ? 1 : 0, g_locks_awb ? 1 : 0,
                  (g_audio_wanted && g_audio_ready) ? 1 : 0, g_sh.power.c_str(), model.empty() ? "-" : model.c_str());
    return b;
  }
  if (cmd == "status") {
    std::lock_guard<std::mutex> l(g_sh.m);
    if (g_paused) return "paused";
    if (!g_sh.streaming) return "waiting for a phone";
    char b[320];
    std::snprintf(b, sizeof b,
                  "streaming (%s) | %s camera (%s) %dx%d | %.1f fps | %.2f Mbit/s | target %d kbps | delay +%.0f ms",
                  g_sh.transport.c_str(), g_sh.info.front ? "front" : "back", g_sh.info.api == 2 ? "Camera2" : "Camera1",
                  g_sh.info.width, g_sh.info.height, g_sh.fps, g_sh.kbps / 1000.0, g_sh.bitrate_kbps, g_sh.delay_ms);
    return b;
  }

  std::string key = cmd, val = arg;
  if (cmd == "focus") {
    double x = 0, y = 0;
    if (std::sscanf(line.c_str(), "focus %lf %lf", &x, &y) != 2 || x < 0 || x > 1 || y < 0 || y > 1)
      return "error: focus X Y  (each 0..1, from the top-left of the upright picture)";
    {
      std::lock_guard<std::mutex> l(g_sh.m);
      if (g_sh.fd < 0) return "error: no phone connected";
    }
    std::vector<uint8_t> p = be16(unsigned(x * 65535));
    const auto py = be16(unsigned(y * 65535));
    p.insert(p.end(), py.begin(), py.end());
    return send_to_phone(pc::CMD_TAP_FOCUS, p) ? "ok" : "error: could not send to the phone";
  }
  if (cmd == "keyframe") {
    {
      std::lock_guard<std::mutex> l(g_sh.m);
      if (g_sh.fd < 0) return "error: no phone connected";
    }
    return send_to_phone(pc::CMD_REQUEST_KEYFRAME, {}) ? "ok" : "error: could not send to the phone";
  }
  static const std::set<std::string> known = {"camera", "torch", "zoom", "bitrate", "fps", "res", "mirror", "brightness",
                                              "contrast", "rotate", "fit", "ev", "ae-lock", "awb-lock", "audio", "power"};
  if (!known.count(key))
    return "error: unknown command (camera, torch, zoom, focus, bitrate, fps, res, mirror, brightness, contrast, rotate, "
           "fit, ev, ae-lock, awb-lock, audio, power, keyframe, profile, pause, resume, launch, quit, status, state)";
  if (n < 2) return "error: " + key + " needs a value";
  const std::string r = apply_setting(key, val);
  if (r == "ok" && (persisted_key(key) || key == "res" || (key == "camera" && val != "toggle"))) {
    int rw = 0, rh = 0;
    g_profile.set(key, key == "res" && parse_res(val, rw, rh) ? std::to_string(rw) + "x" + std::to_string(rh) : val);
  }
  return r;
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

static void emit_frame(pc::Sink& sink, const uint8_t* yuyv) {
  if (!sink.write(yuyv)) std::fprintf(stderr, "sink write failed\n");
  if (g_preview.wanted()) g_preview.push_yuyv(yuyv, g_out_w, g_out_h);
}

// Reads one stream until it ends. Returns true if at least one INFO packet was seen.
static bool run_session(int fd, const Options& o, const char* transport, bool use_abr, pc::Decoder& dec,
                        pc::Converter& conv, pc::Sink& sink, std::vector<uint8_t>& yuyv, long& total_frames) {
  const bool wifi = std::strcmp(transport, "wifi") == 0;
  pc::Info info;
  bool have_info = false, profile_pending = false;
  std::vector<uint8_t> payload, joined, config;
  dec.flush();

  // "delay above best" = arrival time minus the phone's timestamp, relative to the smallest value
  // seen in the last ~10 s (not the whole session, so slow clock drift cannot inflate it).
  std::deque<int64_t> window_mins;
  int64_t cur_min = INT64_MAX;
  int64_t win_start = now_us();
  long win_frames = 0;
  size_t win_bytes = 0, win_audio = 0;
  double win_proc_ms = 0, win_delay_sum = 0, win_delay_max = 0, win_gap_max = 0;
  int64_t last_arrival = 0;

  int cur_kbps = o.bitrate_kbps > 0 ? o.bitrate_kbps : (wifi ? 3000 : 4000);
  int stable_windows = 0, cooldown = 0;
  {
    std::lock_guard<std::mutex> l(g_sh.m);
    g_sh.fd = fd;
    g_sh.streaming = false;
    g_sh.bitrate_kbps = cur_kbps;
    g_sh.transport = transport;
    g_sh.ev = 0;
    g_sh.power = "normal";
  }
  if (wifi || o.bitrate_kbps > 0) send_to_phone(pc::CMD_SET_BITRATE, be32(uint32_t(cur_kbps) * 1000));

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
      case pc::TYPE_DEVICE: {
        const std::string s(payload.begin(), payload.begin() + h.length);
        const size_t nl = s.find('\n');
        const std::string id = nl == std::string::npos ? s : s.substr(0, nl);
        const std::string model = nl == std::string::npos ? "" : s.substr(nl + 1);
        g_profile.select(id, model);
        apply_profile_local();
        profile_pending = g_profile.active();
        std::fprintf(stderr, "phone: %s (id %s)%s\n", model.empty() ? "unknown model" : model.c_str(), id.c_str(),
                     g_profile.active() ? ", profile loaded" : "");
        break;
      }
      case pc::TYPE_AUDIO:
        if (g_audio_wanted && g_audio.running()) {
          g_audio.push(payload.data(), h.length);
          win_audio += h.length;
        }
        break;
      case pc::TYPE_INFO:
        if (pc::parse_info(payload.data(), h.length, info)) {
          have_info = true;
          std::fprintf(stderr, "phone: %dx%d @%d fps, %s camera, %s, rotation %d\n", info.width, info.height,
                       info.fps, info.front ? "front" : "back", info.api == 2 ? "Camera2" : "Camera1", info.rotation);
          window_mins.clear();  // the phone may have restarted its encoder (timestamps restart)
          cur_min = INT64_MAX;
          {
            std::lock_guard<std::mutex> l(g_sh.m);
            g_sh.info = info;
            g_sh.streaming = true;
            g_sh.state = "streaming";
          }
          if (profile_pending) {  // first INFO after the profile was selected: push the saved settings
            profile_pending = false;
            apply_profile_phone(info);
          } else if (g_profile.active()) {  // later INFO: remember camera/resolution changes
            g_profile.set("camera", info.front ? "front" : "back");
            g_profile.set("res", std::to_string(info.width) + "x" + std::to_string(info.height));
          }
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
        const pc::Adjust adj = current_adjust();
        dec.decode(data, len, [&](const AVFrame* f) {
          if (conv.convert(f, info.rotation, adj, yuyv.data())) emit_frame(sink, yuyv.data());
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
                   " | max gap %.0f ms | audio %.0f kbit/s\n",
                   fps, mbit, win_proc_ms / win_frames, avg_delay, win_delay_max, win_gap_max,
                   win_audio * 8 / secs / 1000.0);
      win_audio = 0;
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
    g_sh.transport = "-";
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

// ---- the three ways of reaching a phone, as steps the main loop can combine ----------------------

enum class Step { NoPhone, Streamed, Failed };

struct Ctx {
  Options& o;
  pc::Sink& sink;
  pc::Decoder& dec;
  pc::Converter& conv;
  std::vector<uint8_t>& yuyv;
  std::vector<uint8_t>& blank;
  long total_frames = 0;
  std::string last_msg;
  int64_t last_idle = 0;
  Ctx(Options& o_, pc::Sink& s_, pc::Decoder& d_, pc::Converter& c_, std::vector<uint8_t>& y_, std::vector<uint8_t>& b_)
      : o(o_), sink(s_), dec(d_), conv(c_), yuyv(y_), blank(b_) {}

  void blank_out() { emit_frame(sink, blank.data()); }
  void idle_tick() {
    const int64_t t = now_us();
    if (t - last_idle > 1000000) {
      blank_out();
      last_idle = t;
    }
  }
  void say_once(const std::string& m) {
    if (m != last_msg) std::fprintf(stderr, "%s\n", m.c_str());
    last_msg = m;
  }
  void finish_session(int fd, bool streamed) {
    ::close(fd);
    blank_out();
    g_profile.clear_selection();
    if (streamed) std::fprintf(stderr, "stream ended (%ld frames so far); waiting for the phone...\n", total_frames);
    last_msg.clear();
  }
  bool abr_for(bool wifi) const { return o.abr == 1 || (o.abr == -1 && wifi); }
};

static Step raw_step(Ctx& c, const std::string& host, int port) {
  if (g_paused) { set_state("paused"); c.idle_tick(); sleep_ms(300); return Step::NoPhone; }
  set_state("waiting");
  const int fd = pc::tcp_connect(host, port, 500);
  if (fd < 0) { c.idle_tick(); sleep_ms(300); return Step::NoPhone; }
  std::fprintf(stderr, "connected to %s:%d\n", host.c_str(), port);
  g_drop = false;
  const bool streamed = run_session(fd, c.o, "raw", c.abr_for(false), c.dec, c.conv, c.sink, c.yuyv, c.total_frames);
  c.finish_session(fd, streamed);
  if (!streamed) sleep_ms(1000);
  return streamed ? Step::Streamed : Step::Failed;
}

static Step wifi_step(Ctx& c, pc::PairStore& store, pc::DeviceWatcher* usb_watch) {
  set_state("waiting");
  std::string host;
  int port = c.o.port;
  if (!resolve_wifi(c.o, host, port, true)) {
    c.say_once("no phone found yet (is PhoneCam open on the phone, same Wi-Fi?)");
    c.idle_tick();
    if (c.o.mode == Mode::Wifi) sleep_ms(1000);
    return Step::NoPhone;
  }
  const int fd = pc::tcp_connect(host, port, 2000);
  if (fd < 0) { c.say_once("cannot connect to " + host); c.idle_tick(); sleep_ms(2000); return Step::Failed; }
  std::string err;
  g_drop = false;
  if (!pc::handshake(fd, g_drop, store, "", err)) {
    c.say_once(err);
    ::close(fd);
    c.idle_tick();
    sleep_ms(3000);
    return Step::Failed;
  }
  std::fprintf(stderr, "connected to %s:%d (Wi-Fi)\n", host.c_str(), port);

  // Auto mode: while on Wi-Fi, watch for USB coming back and move over (USB has lower latency).
  std::atomic<bool> mon_run{true};
  std::thread mon;
  if (usb_watch) {
    mon = std::thread([&] {
      int stable = 0;
      while (mon_run && !g_stop) {
        sleep_ms(500);
        bool unauth = false;
        const bool usb = now_us() >= g_usb_block_until_us && !usb_watch->pick(c.o.serial, &unauth).empty();
        stable = usb ? stable + 1 : 0;
        if (stable >= 10) {  // 5 s of a stable USB connection
          std::fprintf(stderr, "USB is back: switching from Wi-Fi to USB\n");
          g_drop = true;
          return;
        }
      }
    });
  }
  const bool streamed = run_session(fd, c.o, "wifi", c.abr_for(true), c.dec, c.conv, c.sink, c.yuyv, c.total_frames);
  mon_run = false;
  if (mon.joinable()) mon.join();
  c.finish_session(fd, streamed);
  g_drop = g_stop.load();
  sleep_ms(streamed ? 300 : 1500);
  return streamed ? Step::Streamed : Step::Failed;
}

struct UsbState {
  pc::DeviceWatcher watcher;
  std::mutex cur_m;
  std::string cur_serial;
  std::set<std::string> launched;  // phones whose app we already started since they were plugged in
};

static Step usb_step(Ctx& c, UsbState& u, bool wait_when_idle) {
  const Options& o = c.o;
  for (auto it = u.launched.begin(); it != u.launched.end();) {
    if (!u.watcher.online(*it)) it = u.launched.erase(it);  // unplugged: next plug-in launches again
    else ++it;
  }
  bool unauthorized = false;
  const std::string serial = u.watcher.pick(o.serial, &unauthorized);
  if (serial.empty()) {
    set_state("waiting");
    c.say_once(unauthorized ? "phone found but not authorised: unlock it and accept the USB debugging prompt"
                            : "waiting for a phone...");
    c.idle_tick();
    if (wait_when_idle) u.watcher.wait_change(1000);
    return Step::NoPhone;
  }
  const pc::Adb adb{serial};
  std::string err;
  const bool forced = g_launch_now.exchange(false);
  const bool want_launch = o.launch && (o.launch_mode == "always" || forced || !u.launched.count(serial));
  set_state(want_launch ? "launching" : "idle", serial);
  if (!adb.prepare(o.port, want_launch, o.launch_opts, err)) {
    set_state("error", serial);
    c.say_once(err);
    c.idle_tick();
    if (wait_when_idle) u.watcher.wait_change(1500);
    return Step::Failed;
  }
  if (want_launch) u.launched.insert(serial);
  if (want_launch) std::fprintf(stderr, "phone %s ready, app launched, connecting\n", serial.c_str());
  else c.say_once("phone " + serial + ": app is not running (launch mode '" + o.launch_mode +
                  "'). Open PhoneCam on the phone, or run: phonecamd ctl launch");
  {
    std::lock_guard<std::mutex> l(u.cur_m);
    u.cur_serial = serial;
    g_drop = !u.watcher.online(serial);
  }
  int fd = -1;
  const auto deadline = Clock::now() + std::chrono::seconds(want_launch ? 15 : 3);
  while (!g_drop && Clock::now() < deadline) {
    fd = pc::tcp_connect("127.0.0.1", o.port, 500);
    if (fd >= 0) break;
    c.idle_tick();
    sleep_ms(300);
  }
  bool streamed = false;
  if (fd >= 0) {
    std::fprintf(stderr, "connected to 127.0.0.1:%d (USB)\n", o.port);
    streamed = run_session(fd, o, "usb", c.abr_for(false), c.dec, c.conv, c.sink, c.yuyv, c.total_frames);
    c.finish_session(fd, streamed);
  }
  {
    std::lock_guard<std::mutex> l(u.cur_m);
    u.cur_serial.clear();
  }
  g_drop = g_stop.load();
  if (!streamed) {
    if (o.mode == Mode::Auto) g_usb_block_until_us = now_us() + 30 * 1000000LL;  // let Wi-Fi have a go for a while
    sleep_ms(want_launch ? 1000 : 2000);  // adb forward accepts even before the app listens; back off
  }
  return streamed ? Step::Streamed : Step::Failed;
}

static std::string pick_apk() {
  namespace fs = std::filesystem;
  for (const char* p : {"app/build/outputs/apk/debug/PhoneCam-debug.apk", "/usr/share/phonecam/phonecam.apk"}) {
    std::error_code ec;
    if (fs::exists(p, ec)) return p;
  }
  return "app/build/outputs/apk/debug/PhoneCam-debug.apk";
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
  if (o.launch_opts.apk.empty()) o.launch_opts.apk = pick_apk();
  o.launch_opts.bitrate_kbps = o.bitrate_kbps;
  g_defaults = o.adjust;
  reset_live_to_defaults();
  g_profile.enable(o.profiles);
  g_out_w = o.width;
  g_out_h = o.height;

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

  pc::VirtualMic vmic;
  if (o.audio) {
    if (!o.audio_file.empty()) g_audio_ready = g_audio.start_file(o.audio_file);
    else if (vmic.create()) g_audio_ready = g_audio.start_pulse();
  }
  g_audio_wanted = g_audio_ready.load();

  pc::ControlServer ctl;
  if (!ctl.start(handle_ctl)) std::fprintf(stderr, "warning: control socket unavailable (phonecamd ctl will not work)\n");
  if (!g_preview.start()) std::fprintf(stderr, "warning: preview socket unavailable (no picture in the GUI)\n");

  Ctx ctx{o, *sink, dec, conv, yuyv, blank};
  pc::PairStore store;

  if (!o.host.empty()) {  // ---- raw TCP (testing / pre-forwarded) ----
    std::string host;
    int port = o.port;
    split_host(o.host, host, port, o.port);
    std::fprintf(stderr, "waiting for a phone...\n");
    while (!g_stop) {
      const Step s = raw_step(ctx, host, port);
      if (o.once && s == Step::Streamed) break;
    }
  } else if (o.mode == Mode::Wifi) {  // ---- Wi-Fi ----
    std::fprintf(stderr, "looking for a paired phone on Wi-Fi...\n");
    while (!g_stop) {
      if (g_paused) { set_state("paused"); ctx.say_once("paused (resume with: phonecamd ctl resume)"); ctx.idle_tick(); sleep_ms(300); continue; }
      const Step s = wifi_step(ctx, store, nullptr);
      if (o.once && s == Step::Streamed) break;
    }
  } else {  // ---- USB through adb (and, in auto mode, Wi-Fi as the fallback) ----
    UsbState usb;
    usb.watcher.on_change = [&] {
      std::lock_guard<std::mutex> l(usb.cur_m);
      if (!usb.cur_serial.empty() && !usb.watcher.online(usb.cur_serial)) g_drop = true;  // unplugged: end the session now
    };
    usb.watcher.start();
    std::fprintf(stderr, o.mode == Mode::Auto ? "waiting for a phone (USB first, Wi-Fi as the fallback)...\n"
                                              : "waiting for a phone...\n");
    while (!g_stop) {
      if (g_paused) {
        set_state("paused");
        ctx.say_once("paused: not launching or streaming (resume with: phonecamd ctl resume)");
        ctx.idle_tick();
        sleep_ms(300);
        continue;
      }
      Step s;
      if (o.mode == Mode::Usb) {
        s = usb_step(ctx, usb, true);
      } else {
        s = now_us() >= g_usb_block_until_us ? usb_step(ctx, usb, false) : Step::NoPhone;
        if (s != Step::Streamed) {
          if (g_stop || g_paused) continue;
          const Step w = wifi_step(ctx, store, &usb.watcher);
          if (w == Step::Streamed) s = w;
          else if (s == Step::NoPhone) sleep_ms(300);
        }
      }
      if (o.once && s == Step::Streamed) break;
    }
    usb.watcher.stop();
  }
  g_preview.stop();
  g_audio.stop();
  ctl.stop();
  std::fprintf(stderr, "bye (%ld frames)\n", ctx.total_frames);
  return 0;
}
