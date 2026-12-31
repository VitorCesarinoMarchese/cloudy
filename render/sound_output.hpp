#pragma once
#include <functional>
#include <memory>
#include <span>
namespace cloudy {
class SoundOutput {
  public:
    virtual ~SoundOutput() = default;
};
// Plays through the user's default speakers. fill is called on another thread.
std::unique_ptr<SoundOutput> open_sound_output(std::function<void(std::span<float>)> fill);
} // namespace cloudy
