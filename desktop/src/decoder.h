#pragma once
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace pc {

// Low-latency H.264 decoder: no frame threading, no reorder delay.
class Decoder {
 public:
  ~Decoder() {
    avcodec_free_context(&ctx_);
    av_packet_free(&pkt_);
    av_frame_free(&frame_);
  }

  bool open() {
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) {
      std::fprintf(stderr, "no H.264 decoder in this FFmpeg build\n");
      return false;
    }
    ctx_ = avcodec_alloc_context3(codec);
    ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx_->flags2 |= AV_CODEC_FLAG2_FAST;
    ctx_->thread_count = 1;
    if (avcodec_open2(ctx_, codec, nullptr) < 0) {
      std::fprintf(stderr, "avcodec_open2 failed\n");
      return false;
    }
    pkt_ = av_packet_alloc();
    frame_ = av_frame_alloc();
    return pkt_ && frame_;
  }

  void flush() {
    if (ctx_) avcodec_flush_buffers(ctx_);
  }

  // data must be followed by AV_INPUT_BUFFER_PADDING_SIZE zero bytes.
  // Calls cb(const AVFrame*) for every decoded frame; returns the frame count or -1 on error.
  template <class F>
  int decode(const uint8_t* data, size_t n, F&& cb) {
    pkt_->data = const_cast<uint8_t*>(data);
    pkt_->size = static_cast<int>(n);
    int r = avcodec_send_packet(ctx_, pkt_);
    if (r < 0 && r != AVERROR(EAGAIN)) return -1;
    int count = 0;
    while (avcodec_receive_frame(ctx_, frame_) >= 0) {
      cb(static_cast<const AVFrame*>(frame_));
      ++count;
    }
    return count;
  }

 private:
  AVCodecContext* ctx_ = nullptr;
  AVPacket* pkt_ = nullptr;
  AVFrame* frame_ = nullptr;
};

// What the user wants done to the picture on the desktop (all cheap, done in one pass).
struct Adjust {
  int user_rotation = 0;  // extra clockwise degrees (0/90/180/270) on top of what the phone asks for
  bool mirror = false;    // flip left-right (after rotation)
  int brightness = 0;     // -100..100
  int contrast = 0;       // -100..100
  bool stretch = false;   // false: keep the aspect ratio and add black bars (letterbox/pillarbox)
};

// Decoded frame -> rotate 0/90/180/270 clockwise -> mirror -> brightness/contrast (luma) ->
// scale to fit the output size (letterboxed unless stretch) -> YUYV.
class Converter {
 public:
  Converter(int out_w, int out_h) : ow_(out_w), oh_(out_h) { work_ = av_frame_alloc(); }
  ~Converter() {
    sws_freeContext(sws_);
    av_frame_free(&work_);
  }

  bool convert(const AVFrame* src, int rotation, const Adjust& adj, uint8_t* dst) {
    int rot = (((rotation + adj.user_rotation) % 360) + 360) % 360;
    rot = rot / 90 * 90;
    const bool planar = src->format == AV_PIX_FMT_YUV420P || src->format == AV_PIX_FMT_YUVJ420P;
    const bool luma = adj.brightness != 0 || adj.contrast != 0;
    const AVFrame* in = src;
    if (rot != 0 || adj.mirror || luma) {
      if (!planar) warn_once("rotation/mirror/brightness need yuv420p input; sending the picture unchanged");
      else if (transform(src, rot, adj.mirror, luma ? lut(adj) : nullptr)) in = work_;
    }

    int fw = ow_, fh = oh_;
    if (!adj.stretch) {
      const double sc = std::min(double(ow_) / in->width, double(oh_) / in->height);
      fw = std::min(ow_, std::max(2, int(in->width * sc) & ~1));
      fh = std::min(oh_, std::max(2, int(in->height * sc) & ~1));
    }
    sws_ = sws_getCachedContext(sws_, in->width, in->height, static_cast<AVPixelFormat>(in->format), fw, fh,
                                AV_PIX_FMT_YUYV422, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_) return false;
    if (fw == ow_ && fh == oh_) {
      uint8_t* dd[4] = {dst, nullptr, nullptr, nullptr};
      int dl[4] = {ow_ * 2, 0, 0, 0};
      sws_scale(sws_, in->data, in->linesize, 0, in->height, dd, dl);
      bars_for_ = nullptr;
      return true;
    }
    tmp_.resize(static_cast<size_t>(fw) * fh * 2);
    uint8_t* dd[4] = {tmp_.data(), nullptr, nullptr, nullptr};
    int dl[4] = {fw * 2, 0, 0, 0};
    sws_scale(sws_, in->data, in->linesize, 0, in->height, dd, dl);
    const int ox = ((ow_ - fw) / 2) & ~1, oy = (oh_ - fh) / 2;
    if (bars_for_ != dst || bars_w_ != fw || bars_h_ != fh) {  // geometry changed: repaint the black bars
      for (size_t i = 0; i + 3 < static_cast<size_t>(ow_) * oh_ * 2; i += 4) {
        dst[i] = 16; dst[i + 1] = 128; dst[i + 2] = 16; dst[i + 3] = 128;
      }
      bars_for_ = dst;
      bars_w_ = fw;
      bars_h_ = fh;
    }
    for (int y = 0; y < fh; ++y)
      std::memcpy(dst + (static_cast<size_t>(oy + y) * ow_ + ox) * 2, tmp_.data() + static_cast<size_t>(y) * fw * 2,
                  static_cast<size_t>(fw) * 2);
    return true;
  }

 private:
  const uint8_t* lut(const Adjust& a) {
    if (a.brightness != lut_b_ || a.contrast != lut_c_) {
      const double c = 1.0 + a.contrast / 100.0;
      for (int v = 0; v < 256; ++v)
        lut_[v] = static_cast<uint8_t>(std::clamp(int(std::lround((v - 128) * c + 128 + a.brightness)), 0, 255));
      lut_b_ = a.brightness;
      lut_c_ = a.contrast;
    }
    return lut_.data();
  }

  // Source pixel for destination (x, y) after a clockwise rotation (sw x sh source plane):
  //   0: (x, y)   90: (y, sh-1-x)   180: (sw-1-x, sh-1-y)   270: (sw-1-y, x)
  bool transform(const AVFrame* s, int rot, bool mirror, const uint8_t* l) {
    const bool swap = rot == 90 || rot == 270;
    const int dw = swap ? s->height : s->width, dh = swap ? s->width : s->height;
    if (work_->width != dw || work_->height != dh || work_->format != s->format) {
      av_frame_unref(work_);
      work_->format = s->format;
      work_->width = dw;
      work_->height = dh;
      if (av_frame_get_buffer(work_, 32) < 0) return false;
    }
    for (int p = 0; p < 3; ++p) {
      const int sw = p ? (s->width + 1) / 2 : s->width, sh = p ? (s->height + 1) / 2 : s->height;
      const int pw = p ? (dw + 1) / 2 : dw, ph = p ? (dh + 1) / 2 : dh;
      const ptrdiff_t ls = s->linesize[p];
      const uint8_t* sp = s->data[p];
      const uint8_t* lp = p == 0 ? l : nullptr;
      for (int y = 0; y < ph; ++y) {
        ptrdiff_t base, step;
        switch (rot) {
          case 90: base = (sh - 1) * ls + y; step = -ls; break;
          case 180: base = (sh - 1 - y) * ls + (sw - 1); step = -1; break;
          case 270: base = (sw - 1 - y); step = ls; break;
          default: base = y * ls; step = 1; break;
        }
        const uint8_t* q = sp + base;
        if (mirror) {
          q += (pw - 1) * step;
          step = -step;
        }
        uint8_t* d = work_->data[p] + static_cast<ptrdiff_t>(y) * work_->linesize[p];
        if (lp) for (int x = 0; x < pw; ++x, q += step) d[x] = lp[*q];
        else for (int x = 0; x < pw; ++x, q += step) d[x] = *q;
      }
    }
    return true;
  }

  void warn_once(const char* msg) {
    if (warned_) return;
    warned_ = true;
    std::fprintf(stderr, "warning: %s\n", msg);
  }

  int ow_, oh_;
  SwsContext* sws_ = nullptr;
  AVFrame* work_ = nullptr;
  std::vector<uint8_t> tmp_;
  std::array<uint8_t, 256> lut_{};
  int lut_b_ = 1000, lut_c_ = 1000;
  const uint8_t* bars_for_ = nullptr;
  int bars_w_ = 0, bars_h_ = 0;
  bool warned_ = false;
};

}  // namespace pc
