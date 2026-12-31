#pragma once
#include "codec/sound.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <span>
namespace cloudy {
// Adds up the sound of several apps into blocks. The apps set the pace: a block is ready once
// every app that is playing has delivered its part.
class SoundMixer {
    static constexpr std::uint64_t pause_us = 30000; // Then an app is no longer waited for.
    static constexpr std::size_t most_waiting = 10 * sound_block;
    struct App {
        std::deque<float> samples;
        std::uint64_t arrived_us = 0;
    };
    std::map<std::uint32_t, App> apps_;

  public:
    void add(std::uint32_t id, std::span<const float> samples, std::uint64_t now) {
        auto &app = apps_[id];
        app.arrived_us = now;
        app.samples.insert(app.samples.end(), samples.begin(), samples.end());
        if (app.samples.size() > most_waiting) // Two sound cards never run at the same speed.
            app.samples.erase(app.samples.begin(),
                              app.samples.end() - static_cast<std::ptrdiff_t>(sound_block));
    }
    void remove(std::uint32_t id) {
        apps_.erase(id);
    }
    // Calls ready with each finished block.
    void mix(std::uint64_t now, auto ready) {
        while (true) {
            bool some = false;
            for (const auto &[id, app] : apps_) {
                if (app.samples.size() >= sound_block)
                    some = true;
                else if (now - app.arrived_us < pause_us)
                    return;
            }
            if (!some)
                return;
            std::array<float, sound_block> block{};
            for (auto &[id, app] : apps_) {
                const auto count = std::min(sound_block, app.samples.size());
                for (std::size_t i = 0; i < count; ++i)
                    block[i] += app.samples[i];
                app.samples.erase(app.samples.begin(),
                                  app.samples.begin() + static_cast<std::ptrdiff_t>(count));
            }
            for (auto &sample : block)
                sample = std::clamp(sample, -1.0F, 1.0F);
            ready(std::span<const float, sound_block>(block));
        }
    }
};
} // namespace cloudy
