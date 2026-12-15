// Unit test for pc::Converter: rotation 0/90/180/270, mirror, brightness/contrast, letterbox.
// Run: desktop/build/convtest   (exit code 0 = pass)
#include <cstdio>
#include <vector>

#include "../src/decoder.h"

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { ++g_fail; std::fprintf(stderr, "FAIL line %d: ", __LINE__); std::fprintf(stderr, __VA_ARGS__); std::fprintf(stderr, "\n"); } } while (0)

static AVFrame* make(int w, int h) {
  AVFrame* f = av_frame_alloc();
  f->format = AV_PIX_FMT_YUV420P;
  f->width = w;
  f->height = h;
  av_frame_get_buffer(f, 32);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) f->data[0][y * f->linesize[0] + x] = static_cast<uint8_t>(20 + x + 12 * y);
  for (int p = 1; p < 3; ++p)
    for (int y = 0; y < h / 2; ++y)
      for (int x = 0; x < w / 2; ++x) f->data[p][y * f->linesize[p] + x] = 128;
  return f;
}
static int srcY(const AVFrame* f, int x, int y) { return f->data[0][y * f->linesize[0] + x]; }
static int outY(const std::vector<uint8_t>& o, int ow, int x, int y) { return o[(static_cast<size_t>(y) * ow + x) * 2]; }

int main() {
  const int W = 16, H = 8;
  AVFrame* f = make(W, H);
  for (int rot : {0, 90, 180, 270}) {
    for (int mirror = 0; mirror < 2; ++mirror) {
      const bool swap = rot == 90 || rot == 270;
      const int ow = swap ? H : W, oh = swap ? W : H;
      pc::Converter c(ow, oh);
      std::vector<uint8_t> out(static_cast<size_t>(ow) * oh * 2);
      pc::Adjust a;
      a.mirror = mirror;
      CHECK(c.convert(f, rot, a, out.data()), "convert");
      int bad = 0;
      for (int y = 0; y < oh; ++y)
        for (int x = 0; x < ow; ++x) {
          const int xx = mirror ? ow - 1 - x : x;
          int sx, sy;
          switch (rot) {
            case 90: sx = y; sy = H - 1 - xx; break;
            case 180: sx = W - 1 - xx; sy = H - 1 - y; break;
            case 270: sx = W - 1 - y; sy = xx; break;
            default: sx = xx; sy = y; break;
          }
          if (outY(out, ow, x, y) != srcY(f, sx, sy)) ++bad;
        }
      CHECK(bad == 0, "rotation %d mirror %d: %d wrong pixels", rot, mirror, bad);
    }
  }
  {  // user rotation adds to the phone's
    pc::Converter c(H, W);
    std::vector<uint8_t> o1(H * W * 2), o2(H * W * 2);
    pc::Adjust a;
    c.convert(f, 90, a, o1.data());
    a.user_rotation = 90;
    c.convert(f, 0, a, o2.data());
    CHECK(o1 == o2, "phone 90 must equal user 90");
  }
  {  // brightness / contrast on luma
    pc::Converter c(W, H);
    std::vector<uint8_t> o(W * H * 2);
    pc::Adjust a;
    a.brightness = 10;
    c.convert(f, 0, a, o.data());
    CHECK(outY(o, W, 3, 2) == srcY(f, 3, 2) + 10, "brightness +10: %d vs %d", outY(o, W, 3, 2), srcY(f, 3, 2) + 10);
    a.brightness = 0;
    a.contrast = 100;  // x2 around 128
    c.convert(f, 0, a, o.data());
    const int s = srcY(f, 3, 2), e = std::min(255, std::max(0, (s - 128) * 2 + 128));
    CHECK(outY(o, W, 3, 2) == e, "contrast +100: %d vs %d", outY(o, W, 3, 2), e);
  }
  {  // letterbox: 16x8 picture in a 16x16 frame -> 4 black rows on top and bottom, picture in the middle
    pc::Converter c(16, 16);
    std::vector<uint8_t> o(16 * 16 * 2);
    pc::Adjust a;
    c.convert(f, 0, a, o.data());
    CHECK(outY(o, 16, 5, 0) == 16 && outY(o, 16, 5, 3) == 16 && outY(o, 16, 5, 12) == 16, "black bars");
    CHECK(outY(o, 16, 5, 4) == srcY(f, 5, 0) && outY(o, 16, 5, 11) == srcY(f, 5, 7), "picture rows");
    // pillarbox: 8x16 output for a 16x8 picture scaled to 8x4
    pc::Converter p(8, 16);
    std::vector<uint8_t> o2(8 * 16 * 2);
    p.convert(f, 0, a, o2.data());
    CHECK(outY(o2, 8, 0, 0) == 16 && outY(o2, 8, 0, 15) == 16, "pillar bars top/bottom");
    a.stretch = true;
    p.convert(f, 0, a, o2.data());
    CHECK(outY(o2, 8, 0, 0) != 16, "stretch fills the frame");
  }
  av_frame_free(&f);
  std::printf(g_fail ? "convtest: FAILED (%d)\n" : "convtest: PASS\n", g_fail);
  return g_fail ? 1 : 0;
}
