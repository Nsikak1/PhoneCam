// PhoneCam wire protocol v3 (must match app/.../stream/Protocol.kt). v2 and v3 only ADD to v1.
//
// Phone -> desktop, every packet:
//   'P' 'C' | type(1) | flags(1) | pts_us(8, big endian) | length(4, big endian) | payload
//   INFO   payload (>= 9 bytes): width(2) height(2) fps(1) codec(1: 1=H.264) rotation(2) front(1)
//                    [v2: api(1: 1=Camera1 2=Camera2) caps(1: bit0 torch, bit1 zoom, bit2 focus)]
//   CONFIG payload: H.264 SPS+PPS, Annex-B
//   VIDEO  payload: one H.264 access unit, Annex-B; flags bit0 = keyframe
//   AUTH_CHALLENGE (Wi-Fi/TCP only, sent first): nonce(16) phone_id(8) flags(1: bit0 = pairing open)
//   AUTH_RESULT    (Wi-Fi/TCP only): ok(1)
//   DEVICE [v3]: utf8 "<stable id>\n<model name>"; sent first, once per connection (selects the per-phone profile)
//   AUDIO  [v3]: raw PCM, signed 16-bit little endian, 48000 Hz, mono, ~20 ms per packet (pts_us = capture time)
// Desktop -> phone, control:
//   cmd(1) | length(2, big endian) | payload
//   1 REQUEST_KEYFRAME   2 SET_BITRATE (u32 bits/s)   3 SWITCH_CAMERA (u8: 0 back, 1 front, 2 toggle)
//   4 SET_TORCH (u8)     5 SET_ZOOM (u16 = ratio * 100)   6 TAP_FOCUS (u16 x, u16 y; 0..65535 of the upright image)
//   7 SET_EV (i8, exposure compensation steps)   8 SET_LOCKS (u8: bit0 AE lock, bit1 AWB lock)
//   9 SET_AUDIO (u8)   12 SET_RESOLUTION (u16 w, u16 h)   13 SET_POWER (u8: 0 normal, 1 dim, 2 screen off)
//   14 SET_FPS (u8)
//   10 AUTH (client_id(16) hmac(32))   11 PAIR (client_id(16) hmac(32))
// Auth (Wi-Fi only; USB is trusted because adb already is):
//   AUTH proof = HMAC-SHA256(secret, "auth" || nonce || client_id)
//   PAIR proof = HMAC-SHA256(pairing_code_ascii, "pair" || nonce || client_id)
//   secret     = HMAC-SHA256(pairing_code_ascii, "secret" || nonce || client_id)   (never sent)
#pragma once
#include <cstddef>
#include <cstdint>

namespace pc {

constexpr uint8_t MAGIC0 = 'P';
constexpr uint8_t MAGIC1 = 'C';
constexpr size_t HEADER_SIZE = 16;
constexpr uint32_t MAX_PAYLOAD = 16u * 1024u * 1024u;

enum PacketType : uint8_t { TYPE_INFO = 1, TYPE_CONFIG = 2, TYPE_VIDEO = 3, TYPE_AUTH_CHALLENGE = 4, TYPE_AUTH_RESULT = 5,
                              TYPE_DEVICE = 6, TYPE_AUDIO = 7 };
enum Command : uint8_t {
  CMD_REQUEST_KEYFRAME = 1, CMD_SET_BITRATE = 2, CMD_SWITCH_CAMERA = 3, CMD_SET_TORCH = 4,
  CMD_SET_ZOOM = 5, CMD_TAP_FOCUS = 6, CMD_SET_EV = 7, CMD_SET_LOCKS = 8, CMD_SET_AUDIO = 9,
  CMD_AUTH = 10, CMD_PAIR = 11, CMD_SET_RESOLUTION = 12, CMD_SET_POWER = 13, CMD_SET_FPS = 14
};
constexpr uint8_t FLAG_KEY = 1;
constexpr uint8_t CAP_TORCH = 1, CAP_ZOOM = 2, CAP_FOCUS = 4, CAP_EXPOSURE = 8, CAP_AUDIO = 16;
constexpr int AUDIO_RATE = 48000;

constexpr int DEFAULT_PORT = 27183;
constexpr const char* LOCAL_SOCKET = "phonecam";
constexpr const char* APP_PACKAGE = "ng.name.nsikak.phonecam";
constexpr const char* MDNS_SERVICE = "_phonecam._tcp.local";

struct Header {
  uint8_t type = 0;
  uint8_t flags = 0;
  int64_t pts_us = 0;
  uint32_t length = 0;
};

struct Info {
  int width = 0, height = 0, fps = 0, codec = 0, rotation = 0;
  bool front = false;
  int api = 1, caps = 0;
};

inline uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
inline uint32_t rd32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
inline uint64_t rd64(const uint8_t* p) { return (uint64_t(rd32(p)) << 32) | rd32(p + 4); }

inline bool parse_header(const uint8_t* b, Header& h) {
  if (b[0] != MAGIC0 || b[1] != MAGIC1) return false;
  h.type = b[2];
  h.flags = b[3];
  h.pts_us = static_cast<int64_t>(rd64(b + 4));
  h.length = rd32(b + 12);
  return true;
}

inline bool parse_info(const uint8_t* p, size_t n, Info& i) {
  if (n < 9) return false;
  i.width = rd16(p);
  i.height = rd16(p + 2);
  i.fps = p[4];
  i.codec = p[5];
  i.rotation = rd16(p + 6);
  i.front = p[8] != 0;
  i.api = n >= 11 ? p[9] : 1;
  i.caps = n >= 11 ? p[10] : 0;
  return true;
}

}  // namespace pc
