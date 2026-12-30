#pragma once
#include "media/video_frame.hpp"
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>
namespace cloudy {
// Hands decoded pictures to another program through standard output. Each one is a
// 16-byte header (magic, width, height, byte count, all big-endian) and its I420 planes
// without padding. A reader that falls behind misses pictures but never delays the network.
class FramePipe {
  public:
    FramePipe();
    ~FramePipe();
    FramePipe(const FramePipe &) = delete;
    FramePipe &operator=(const FramePipe &) = delete;
    void present(const VideoFrame &frame);
    std::uint64_t superseded() const;

  private:
    void write_frames();
    std::vector<std::uint8_t> next_; // Empty when there is nothing to write.
    std::vector<std::uint8_t> packing_;
    std::uint64_t superseded_ = 0;
    bool stopping_ = false;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::thread writer_;
};
} // namespace cloudy
