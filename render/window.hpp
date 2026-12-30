#pragma once
#include "media/raw_frame.hpp"
#include "media/video_frame.hpp"
#include <memory>
#include <string_view>
namespace cloudy {
class VideoWindow {
  public:
    VideoWindow();
    ~VideoWindow();
    VideoWindow(const VideoWindow &) = delete;
    VideoWindow &operator=(const VideoWindow &) = delete;
    bool poll();
    void present(RawFrameView frame);
    void present(const VideoFrame &frame);
    std::string_view renderer() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace cloudy
