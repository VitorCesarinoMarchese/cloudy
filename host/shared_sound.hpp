#pragma once
#include "capture/sound.hpp"
#include "protocol/sound.hpp"
#include <algorithm>
#include <cmath>
#include <mutex>
#include <utility>
#include <vector>
namespace cloudy {
// Encodes sound on the thread it comes from, and keeps the packets until the thread that sends
// the video fetches them. Encoding a picture takes a while, so those two must not wait for
// each other.
class SharedSound {
    static constexpr std::size_t most_waiting = 20; // A fifth of a second. Older sound is useless.
    static constexpr unsigned quiet_blocks = 100;
    SoundEncoder encoder_;
    std::uint64_t sequence_ = 0;
    unsigned quiet_ = 0;
    std::vector<std::byte> previous_;
    std::mutex mutex_;
    std::vector<std::vector<std::byte>> waiting_;
    std::unique_ptr<SoundCapture> capture_; // Last, so that it stops first.

    void add(std::span<const float, sound_block> samples) {
        const bool quiet =
            std::ranges::all_of(samples, [](float sample) { return std::abs(sample) < 1e-5F; });
        quiet_ = quiet ? quiet_ + 1 : 0;
        if (quiet_ > quiet_blocks)
            return; // Nobody misses a second of silence.
        auto block = encoder_.encode(samples);
        auto packet = encode_sound({++sequence_, block, previous_});
        previous_ = std::move(block);
        const std::lock_guard lock(mutex_);
        if (waiting_.size() == most_waiting)
            waiting_.erase(waiting_.begin());
        waiting_.push_back(std::move(packet));
    }

  public:
    // open starts a SoundCapture that calls back with every block.
    explicit SharedSound(auto open)
        : capture_(open([this](std::span<const float, sound_block> samples) { add(samples); })) {}
    std::vector<std::vector<std::byte>> take() {
        const std::lock_guard lock(mutex_);
        return std::exchange(waiting_, {});
    }
};
} // namespace cloudy
