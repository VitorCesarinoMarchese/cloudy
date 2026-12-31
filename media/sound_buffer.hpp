#pragma once
#include "codec/sound.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <span>
namespace cloudy {
struct SoundBufferStats {
    std::uint64_t gaps = 0, dropped_ms = 0;
};
// Evens out the arrival of sound. It keeps a reserve that grows when sound comes too late and
// shrinks when it was never needed. The clocks of two PCs never run at the same speed, so it
// also plays slightly faster or slower, by too little to hear, to keep the reserve steady.
class SoundBuffer {
    using Frame = std::array<float, sound_channels>;
    static constexpr double per_ms = sound_rate / 1000.0;
    static constexpr double least = 15 * per_ms, most = 200 * per_ms, step = 10 * per_ms;
    static constexpr double fastest = 0.003;         // Relative to the normal speed.
    static constexpr double too_much = 100 * per_ms; // Beyond the reserve, so skip ahead.
    static constexpr std::uint64_t late_us = 300000; // A longer gap means the sharer's app paused.
    static constexpr std::uint64_t calm_us = 20000000;
    std::deque<Frame> frames_;
    std::array<Frame, 3> past_{}; // Already played, for interpolation between frames.
    double position_ = 0;         // Between past_[1] and past_[2].
    double reserve_ = 30 * per_ms, usual_ = 0;
    double spare_ = most; // The smallest reserve that remained since watched_since_.
    std::uint64_t watched_since_ = 0, empty_since_ = 0;
    float volume_ = 1, gain_ = 1, fade_ = 0;
    bool playing_ = false;
    SoundBufferStats stats_;

    void watch(std::uint64_t now) {
        spare_ = most;
        watched_since_ = now;
    }
    void advance() {
        past_[0] = past_[1];
        past_[1] = past_[2];
        past_[2] = frames_.empty() ? Frame{} : frames_.front();
        if (!frames_.empty())
            frames_.pop_front();
    }
    // A cubic curve through the frames around position_.
    Frame between() const {
        const auto next = frames_.empty() ? Frame{} : frames_.front();
        const auto t = static_cast<float>(position_);
        Frame result{};
        for (std::size_t i = 0; i < sound_channels; ++i) {
            const auto a = past_[0][i], b = past_[1][i], c = past_[2][i], d = next[i];
            result[i] =
                b +
                0.5F * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
        }
        return result;
    }

  public:
    void add(std::span<const float> samples, std::uint64_t now) {
        if (empty_since_) {
            // It was only late, so wait for more from now on.
            if (now - empty_since_ < late_us) {
                ++stats_.gaps;
                reserve_ = std::min(most, reserve_ + step);
                watch(now);
            }
            empty_since_ = 0;
        }
        for (std::size_t i = 0; i + 1 < samples.size(); i += 2)
            frames_.push_back({samples[i], samples[i + 1]});
        // The network held it back and then sent it all at once.
        const auto limit = static_cast<std::size_t>(reserve_ + too_much);
        if (frames_.size() > limit) {
            const auto extra = frames_.size() - static_cast<std::size_t>(reserve_);
            frames_.erase(frames_.begin(), frames_.begin() + static_cast<std::ptrdiff_t>(extra));
            stats_.dropped_ms += extra * 1000 / sound_rate;
            usual_ = reserve_;
            fade_ = 0;
        }
    }
    void play(std::span<float> out, std::uint64_t now) {
        const auto count = out.size() / sound_channels;
        if (!playing_ &&
            static_cast<double>(frames_.size()) >= reserve_ + static_cast<double>(count)) {
            playing_ = true;
            usual_ = reserve_;
            fade_ = 0;
            watch(now);
        }
        double speed = 1;
        if (playing_) {
            const auto left = static_cast<double>(frames_.size()) - static_cast<double>(count);
            spare_ = std::min(spare_, std::max(0.0, left));
            // Averaged over about two seconds, because packets and requests come in bursts.
            const auto share = std::min(1.0, static_cast<double>(count) / (2.0 * sound_rate));
            usual_ += (left - usual_) * share;
            speed += std::clamp((usual_ - reserve_) / (10 * sound_rate), -fastest, fastest);
            if (now - watched_since_ >= calm_us) {
                if (spare_ > least)
                    reserve_ = std::max(least, reserve_ - step / 2);
                watch(now);
            }
        }
        const auto fade_step = 1.0F / (5 * static_cast<float>(per_ms)); // 5 ms avoid a click.
        for (std::size_t i = 0; i < count; ++i) {
            Frame frame{};
            if (playing_) {
                frame = between();
                for (position_ += speed; position_ >= 1; position_ -= 1)
                    advance();
                const auto ending = static_cast<float>(frames_.size()) * fade_step;
                fade_ = std::min({1.0F, fade_ + fade_step, ending});
                if (frames_.empty()) {
                    playing_ = false;
                    empty_since_ = now;
                    past_ = {};
                }
            }
            gain_ += std::clamp(volume_ - gain_, -fade_step, fade_step);
            for (std::size_t channel = 0; channel < sound_channels; ++channel)
                out[i * sound_channels + channel] = frame[channel] * fade_ * gain_;
        }
    }
    // From 0 to 1, as on a slider.
    void set_volume(float volume) {
        volume_ = volume * volume * volume; // Close to how loudness is heard.
    }
    void clear() {
        frames_.clear();
        past_ = {};
        playing_ = false;
        empty_since_ = 0;
    }
    double reserve_ms() const {
        return reserve_ / per_ms;
    }
    double waiting_ms() const {
        return static_cast<double>(frames_.size()) / per_ms;
    }
    const SoundBufferStats &stats() const {
        return stats_;
    }
};
} // namespace cloudy
