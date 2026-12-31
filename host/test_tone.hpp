#pragma once
#include "capture/sound.hpp"
#include "common/runtime.hpp"
#include <array>
#include <cmath>
#include <numbers>
#include <thread>
namespace cloudy {
// A steady 440 Hz tone, to test sound without any app that plays it.
class TestTone final : public SoundCapture {
    std::jthread thread_;

  public:
    explicit TestTone(SoundReady ready)
        : thread_([ready = std::move(ready)](std::stop_token stop) {
              std::array<float, sound_block> samples;
              std::uint64_t frame = 0;
              for (auto due = Clock::now(); !stop.stop_requested();
                   due += std::chrono::milliseconds(10)) {
                  std::this_thread::sleep_until(due);
                  for (std::size_t i = 0; i < samples.size(); i += sound_channels, ++frame)
                      samples[i] = samples[i + 1] = static_cast<float>(
                          0.25 * std::sin(2 * std::numbers::pi * 440 *
                                          static_cast<double>(frame % sound_rate) / sound_rate));
                  ready(samples);
              }
          }) {}
};
} // namespace cloudy
