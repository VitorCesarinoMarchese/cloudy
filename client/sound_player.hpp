#pragma once
#include "common/runtime.hpp"
#include "media/sound_buffer.hpp"
#include "protocol/sound.hpp"
#include "render/sound_output.hpp"
#include <mutex>
#include <ostream>
#include <string_view>
namespace cloudy {
// Plays the sound that arrives with the video.
class SoundPlayer {
    static constexpr std::uint64_t longest_repair = 10; // Blocks. After more, just go on.
    SoundDecoder decoder_;
    std::uint64_t last_ = 0, blocks_ = 0, repaired_ = 0, lost_ = 0;
    std::mutex mutex_; // Guards the buffer, which the output reads on its own thread.
    SoundBuffer buffer_;
    std::unique_ptr<SoundOutput> output_; // Last, so that it stops first.

    void add(std::span<const float> samples) {
        const std::lock_guard lock(mutex_);
        buffer_.add(samples, now_us());
    }

  public:
    SoundPlayer()
        : output_(open_sound_output([this](std::span<float> out) {
              const std::lock_guard lock(mutex_);
              buffer_.play(out, now_us());
          })) {}
    void accept(const SoundPacket &packet) {
        if (packet.sequence <= last_)
            return;
        const auto missing = last_ ? packet.sequence - last_ - 1 : 0;
        last_ = packet.sequence;
        std::array<float, sound_block> samples;
        if (missing > longest_repair) {
            lost_ += missing;
            decoder_.reset();
        } else
            for (auto left = missing; left; --left) {
                if (left == 1 && decoder_.decode(packet.previous, samples))
                    ++repaired_;
                else {
                    decoder_.conceal(samples);
                    ++lost_;
                }
                add(samples);
            }
        if (!decoder_.decode(packet.block, samples))
            decoder_.conceal(samples);
        ++blocks_;
        add(samples);
    }
    void restart() {
        last_ = 0;
        decoder_.reset();
        const std::lock_guard lock(mutex_);
        buffer_.clear();
    }
    // "volume 40" from the parent sets it in percent.
    void obey(std::string_view line) {
        constexpr std::string_view command = "volume ";
        if (!line.starts_with(command))
            return;
        const auto percent = number(line.substr(command.size()), 0, 100);
        const std::lock_guard lock(mutex_);
        buffer_.set_volume(static_cast<float>(percent) / 100);
    }
    void report(std::ostream &out) {
        const std::lock_guard lock(mutex_);
        const auto &stats = buffer_.stats();
        out << " Sound blocks: " << blocks_ << " Sound repaired: " << repaired_
            << " Sound lost: " << lost_ << " Sound gaps: " << stats.gaps
            << " Sound skipped ms: " << stats.dropped_ms
            << " Sound reserve ms: " << buffer_.reserve_ms();
    }
};
} // namespace cloudy
