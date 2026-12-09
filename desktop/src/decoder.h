#pragma once
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}
#include <cstdint>
#include <cstdio>
#include <cstring>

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

// Decoded frame -> (optional 180 degree rotation) -> scaled YUYV at the output size.
class Converter {
 public:
  Converter(int out_w, int out_h) : ow_(out_w), oh_(out_h) { rot_ = av_frame_alloc(); }
  ~Converter() {
    sws_freeContext(sws_);
    av_frame_free(&rot_);
  }

  bool convert(const AVFrame* src, int rotation, uint8_t* dst) {
    const AVFrame* in = src;
    if (rotation == 180) {
      if (rotate180(src)) in = rot_;
      else warn_once("rotation 180 needs yuv420p input; sending unrotated");
    } else if (rotation != 0) {
      warn_once("rotation 90/270 not supported yet; sending unrotated");
    }
    sws_ = sws_getCachedContext(sws_, in->width, in->height, static_cast<AVPixelFormat>(in->format),
                                ow_, oh_, AV_PIX_FMT_YUYV422, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_) return false;
    uint8_t* dd[4] = {dst, nullptr, nullptr, nullptr};
    int dl[4] = {ow_ * 2, 0, 0, 0};
    sws_scale(sws_, in->data, in->linesize, 0, in->height, dd, dl);
    return true;
  }

 private:
  bool rotate180(const AVFrame* src) {
    if (src->format != AV_PIX_FMT_YUV420P && src->format != AV_PIX_FMT_YUVJ420P) return false;
    if (rot_->width != src->width || rot_->height != src->height || rot_->format != src->format) {
      av_frame_unref(rot_);
      rot_->format = src->format;
      rot_->width = src->width;
      rot_->height = src->height;
      if (av_frame_get_buffer(rot_, 32) < 0) return false;
    }
    for (int p = 0; p < 3; ++p) {
      const int pw = p ? (src->width + 1) / 2 : src->width;
      const int ph = p ? (src->height + 1) / 2 : src->height;
      for (int y = 0; y < ph; ++y) {
        const uint8_t* s = src->data[p] + static_cast<ptrdiff_t>(ph - 1 - y) * src->linesize[p];
        uint8_t* d = rot_->data[p] + static_cast<ptrdiff_t>(y) * rot_->linesize[p];
        for (int x = 0; x < pw; ++x) d[x] = s[pw - 1 - x];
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
  AVFrame* rot_ = nullptr;
  bool warned_ = false;
};

}  // namespace pc
