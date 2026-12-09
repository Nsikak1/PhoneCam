// PhoneCam wire protocol v1 (must match app/.../stream/Protocol.kt)
//
// Phone -> desktop, every packet:
//   'P' 'C' | type(1) | flags(1) | pts_us(8, big endian) | length(4, big endian) | payload
//   INFO   payload (9 bytes): width(2) height(2) fps(1) codec(1: 1=H.264) rotation(2) front(1)
//   CONFIG payload: H.264 SPS+PPS, Annex-B
//   VIDEO  payload: one H.264 access unit, Annex-B; flags bit0 = keyframe
// Desktop -> phone, control:
//   cmd(1) | length(2, big endian) | payload
//   1 = REQUEST_KEYFRAME, 2 = SET_BITRATE (u32 bits/s)
#pragma once
#include <cstddef>
#include <cstdint>

namespace pc {

constexpr uint8_t MAGIC0 = 'P';
constexpr uint8_t MAGIC1 = 'C';
constexpr size_t HEADER_SIZE = 16;
constexpr uint32_t MAX_PAYLOAD = 16u * 1024u * 1024u;

enum PacketType : uint8_t { TYPE_INFO = 1, TYPE_CONFIG = 2, TYPE_VIDEO = 3 };
constexpr uint8_t FLAG_KEY = 1;

constexpr int DEFAULT_PORT = 27183;
constexpr const char* LOCAL_SOCKET = "phonecam";
constexpr const char* APP_PACKAGE = "ng.name.nsikak.phonecam";

struct Header {
  uint8_t type = 0;
  uint8_t flags = 0;
  int64_t pts_us = 0;
  uint32_t length = 0;
};

struct Info {
  int width = 0, height = 0, fps = 0, codec = 0, rotation = 0;
  bool front = false;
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
  return true;
}

}  // namespace pc
