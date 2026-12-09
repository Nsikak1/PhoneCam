// phonecamd - receives the PhoneCam stream from the Android app, decodes it with FFmpeg and
// feeds a v4l2loopback device so the phone shows up as a normal Linux webcam.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "adb.h"
#include "decoder.h"
#include "net.h"
#include "protocol.h"
#include "sink.h"

using Clock = std::chrono::steady_clock;

static std::atomic<bool> g_stop{false};
static void on_signal(int) { g_stop = true; }

static int64_t now_us() {
  return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}
static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

struct Options {
  std::string device = "/dev/video10";
  std::string file;    // test mode: write raw YUYV here instead of a v4l2 device
  std::string host;    // direct connection (no adb), e.g. Wi-Fi or the fake phone
  std::string serial;  // adb serial when several phones are attached
  int width = 1280, height = 720;
  int port = pc::DEFAULT_PORT;
  bool launch = true;
  bool once = false;
  long max_frames = 0;
};

static void usage() {
  std::fprintf(stderr,
               "phonecamd - use an Android phone as a Linux webcam\n\n"
               "  --device PATH     v4l2loopback device (default /dev/video10)\n"
               "  --size WxH        output size (default 1280x720)\n"
               "  --serial ID       adb serial, if more than one phone is attached\n"
               "  --port N          TCP port for the adb forward (default %d)\n"
               "  --host HOST       connect straight to HOST:PORT instead of using adb\n"
               "  --no-launch       do not start the phone app through adb\n"
               "  --file PATH       testing: write raw YUYV frames to PATH\n"
               "  --once            testing: exit after the first stream ends\n"
               "  --max-frames N    testing: exit after N frames\n",
               pc::DEFAULT_PORT);
}

static bool parse_args(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; ++i) {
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
    else if (a == "--port" && next(v)) o.port = std::atoi(v.c_str());
    else if (a == "--max-frames" && next(v)) o.max_frames = std::atol(v.c_str());
    else if (a == "--size" && next(v)) {
      if (std::sscanf(v.c_str(), "%dx%d", &o.width, &o.height) != 2 || o.width < 16 || o.height < 16) {
        std::fprintf(stderr, "bad --size\n");
        return false;
      }
    } else if (a == "--no-launch") o.launch = false;
    else if (a == "--once") o.once = true;
    else if (a == "--help" || a == "-h") { usage(); return false; }
    else { std::fprintf(stderr, "unknown or incomplete option: %s\n\n", a.c_str()); usage(); return false; }
  }
  return true;
}

// True if an SPS NAL (type 7) appears in the first bytes of an Annex-B access unit.
static bool has_sps(const uint8_t* d, size_t n) {
  const size_t lim = n < 128 ? n : 128;
  for (size_t i = 0; i + 3 < lim; ++i) {
    if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1 && (d[i + 3] & 0x1F) == 7) return true;
  }
  return false;
}

// Reads one stream until it ends. Returns true if at least one INFO packet was seen.
static bool run_session(int fd, const Options& o, pc::Decoder& dec, pc::Converter& conv, pc::Sink& sink,
                        std::vector<uint8_t>& yuyv, long& total_frames) {
  pc::Info info;
  bool have_info = false;
  std::vector<uint8_t> payload, joined, config;
  uint8_t hdr[pc::HEADER_SIZE];
  dec.flush();

  int64_t base_delay = INT64_MAX;
  int64_t win_start = now_us();
  long win_frames = 0;
  size_t win_bytes = 0;
  double win_proc_ms = 0;
  double win_delay_sum = 0, win_delay_max = 0, win_gap_max = 0;
  int64_t last_arrival = 0;

  while (!g_stop) {
    bool timed_out = false;
    if (!pc::read_exact(fd, hdr, sizeof hdr, g_stop, 5000, &timed_out)) {
      if (timed_out) std::fprintf(stderr, "no data from the phone for 5 s\n");
      return have_info;
    }
    pc::Header h;
    if (!pc::parse_header(hdr, h) || h.length > pc::MAX_PAYLOAD) {
      std::fprintf(stderr, "bad packet header, closing\n");
      return have_info;
    }
    payload.assign(h.length + AV_INPUT_BUFFER_PADDING_SIZE, 0);
    if (!pc::read_exact(fd, payload.data(), h.length, g_stop, 5000, &timed_out)) return have_info;
    const int64_t arrival = now_us();

    switch (h.type) {
      case pc::TYPE_INFO:
        if (pc::parse_info(payload.data(), h.length, info)) {
          have_info = true;
          std::fprintf(stderr, "phone: %dx%d @%d fps, %s camera, rotation %d\n", info.width, info.height,
                       info.fps, info.front ? "front" : "back", info.rotation);
        }
        break;
      case pc::TYPE_CONFIG:
        config.assign(payload.begin(), payload.begin() + h.length);  // prepended to keyframes lacking it
        break;
      case pc::TYPE_VIDEO: {
        // "delay above best": arrival minus phone timestamp, relative to the smallest seen.
        const int64_t delay = arrival - h.pts_us;
        if (delay < base_delay) base_delay = delay;
        int64_t above = delay - base_delay;
        if (above > 2000000) {  // phone restarted its encoder: timestamps restarted
          base_delay = delay;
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
      std::fprintf(stderr,
                   "[stats] %.1f fps | %.2f Mbit/s | decode+convert %.1f ms | delay above best avg %.0f max %.0f ms"
                   " | max gap %.0f ms\n",
                   win_frames / secs, win_bytes * 8 / secs / 1e6, win_proc_ms / win_frames,
                   win_delay_sum / win_frames, win_delay_max, win_gap_max);
      win_start = now;
      win_frames = 0;
      win_bytes = 0;
      win_proc_ms = win_delay_sum = win_delay_max = win_gap_max = 0;
    }
  }
  return have_info;
}

int main(int argc, char** argv) {
  Options o;
  if (!parse_args(argc, argv, o)) return 2;
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
  std::signal(SIGPIPE, SIG_IGN);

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

  const pc::Adb adb{o.serial};
  const bool adb_mode = o.host.empty();
  const std::string host = adb_mode ? "127.0.0.1" : o.host;
  long total_frames = 0;
  std::string last_err;
  int64_t last_idle = 0;
  auto idle_tick = [&] {
    const int64_t t = now_us();
    if (t - last_idle > 1000000) {
      sink->write(blank.data());
      last_idle = t;
    }
  };

  std::fprintf(stderr, "waiting for a phone...\n");
  while (!g_stop) {
    if (adb_mode) {
      std::string err;
      if (!adb.prepare(o.port, o.launch, err)) {
        if (err != last_err) std::fprintf(stderr, "%s\n", err.c_str());
        last_err = err;
        idle_tick();
        sleep_ms(1500);
        continue;
      }
      last_err.clear();
    }

    int fd = -1;
    const auto deadline = Clock::now() + std::chrono::seconds(15);
    while (!g_stop && Clock::now() < deadline) {
      fd = pc::tcp_connect(host, o.port, 500);
      if (fd >= 0) break;
      idle_tick();
      sleep_ms(300);
    }
    if (fd < 0) continue;

    std::fprintf(stderr, "connected to %s:%d\n", host.c_str(), o.port);
    const bool streamed = run_session(fd, o, dec, conv, *sink, yuyv, total_frames);
    ::close(fd);
    sink->write(blank.data());
    if (streamed) std::fprintf(stderr, "stream ended (%ld frames so far); waiting for the phone...\n", total_frames);
    if (o.once && streamed) break;
    if (!streamed) sleep_ms(1000);  // adb forward accepts even before the app listens; back off
  }
  std::fprintf(stderr, "bye (%ld frames)\n", total_frames);
  return 0;
}
