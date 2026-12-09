#pragma once
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

namespace pc {

// Where finished YUYV frames go.
class Sink {
 public:
  virtual ~Sink() = default;
  virtual bool open(int w, int h) = 0;
  virtual bool write(const uint8_t* yuyv) = 0;
};

// Writes frames into a v4l2loopback device (it then shows up as a webcam).
class V4L2Sink : public Sink {
 public:
  explicit V4L2Sink(std::string dev) : dev_(std::move(dev)) {}
  ~V4L2Sink() override {
    if (fd_ >= 0) ::close(fd_);
  }

  // Opens the device and sets the output format. No capability pre-check: with exclusive_caps=1
  // v4l2loopback reports "capture only" while ANY other program (ffplay, Chrome, PipeWire's
  // camera probe) has the device open, which made the old check fail spuriously. We just try
  // the real thing, and retry for a few seconds if something else is holding the device.
  bool open(int w, int h) override {
    std::string last;
    for (int attempt = 0; attempt < 10; ++attempt) {
      if (try_open(w, h, last)) {
        std::fprintf(stderr, "virtual camera: %s %dx%d YUYV\n", dev_.c_str(), w, h);
        return true;
      }
      if (errno == ENOENT || errno == EACCES) break;  // retrying will not help
      usleep(500000);
    }
    std::fprintf(stderr, "cannot use %s: %s\n", dev_.c_str(), last.c_str());
    std::fprintf(stderr, "  not set up?   sudo tools/setup_virtual_cam.sh\n");
    std::fprintf(stderr, "  held by another program?   fuser -v %s   (close it, or: sudo modprobe -r v4l2loopback)\n",
                 dev_.c_str());
    return false;
  }

  bool write(const uint8_t* yuyv) override {
    ssize_t k = ::write(fd_, yuyv, size_);
    return k == static_cast<ssize_t>(size_);
  }

 private:
  bool try_open(int w, int h, std::string& why) {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
    fd_ = ::open(dev_.c_str(), O_RDWR);
    if (fd_ < 0) {
      why = std::string("open: ") + std::strerror(errno);
      return false;
    }
    v4l2_format f{};
    f.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    f.fmt.pix.width = static_cast<__u32>(w);
    f.fmt.pix.height = static_cast<__u32>(h);
    f.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
    f.fmt.pix.field = V4L2_FIELD_NONE;
    f.fmt.pix.bytesperline = static_cast<__u32>(w * 2);
    f.fmt.pix.sizeimage = static_cast<__u32>(w * h * 2);
    f.fmt.pix.colorspace = V4L2_COLORSPACE_SMPTE170M;
    if (ioctl(fd_, VIDIOC_S_FMT, &f) < 0) {
      const int e = errno;
      why = std::string("VIDIOC_S_FMT: ") + std::strerror(e);
      ::close(fd_);
      fd_ = -1;
      errno = e;
      return false;
    }
    size_ = f.fmt.pix.sizeimage;
    return true;
  }

  std::string dev_;
  int fd_ = -1;
  size_t size_ = 0;
};

// Test sink: appends raw YUYV frames to a file.
class FileSink : public Sink {
 public:
  explicit FileSink(std::string path) : path_(std::move(path)) {}
  ~FileSink() override {
    if (f_) std::fclose(f_);
  }
  bool open(int w, int h) override {
    f_ = std::fopen(path_.c_str(), "wb");
    size_ = static_cast<size_t>(w) * static_cast<size_t>(h) * 2;
    if (!f_) std::perror("fopen");
    return f_ != nullptr;
  }
  bool write(const uint8_t* yuyv) override { return std::fwrite(yuyv, 1, size_, f_) == size_; }

 private:
  std::string path_;
  std::FILE* f_ = nullptr;
  size_t size_ = 0;
};

}  // namespace pc
