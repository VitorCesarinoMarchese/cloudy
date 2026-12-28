#pragma once
#include "media/pixels.hpp"
#include <chrono>
#include <memory>
#include <optional>
namespace larp {
// Pixels are borrowed from the capture backend until release() or the next next().
struct CapturedFrame {
    PackedPixels pixels;
    std::uint64_t received_at_us;
};
struct CaptureStats {
    std::uint64_t received = 0, superseded = 0, malformed = 0;
};
class ScreenCapture {
  public:
    virtual ~ScreenCapture() = default;
    virtual std::optional<CapturedFrame> next(std::chrono::milliseconds timeout) = 0;
    // Hands the borrowed pixels back early, so the source can reuse them.
    virtual void release() = 0;
    virtual CaptureStats statistics() const = 0;
};
std::unique_ptr<ScreenCapture> open_screen_capture(unsigned fps);
} // namespace larp
