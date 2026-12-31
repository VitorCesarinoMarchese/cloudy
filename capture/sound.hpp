#pragma once
#include "codec/sound.hpp"
#include <functional>
#include <memory>
namespace cloudy {
// Called on another thread for every block that the apps on this PC play.
using SoundReady = std::function<void(std::span<const float, sound_block>)>;
class SoundCapture {
  public:
    virtual ~SoundCapture() = default;
};
// Everything except voice chat and what Cloudy itself plays. What the user hears stays the same.
std::unique_ptr<SoundCapture> open_sound_capture(SoundReady ready);
} // namespace cloudy
