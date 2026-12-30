#pragma once
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
namespace cloudy {
// Decides how much faster than the careful default a frame may leave. Spreading
// packets protects small queues but delays every frame, so the speed doubles for
// each second without loss. A loss restores the default, and each further loss
// doubles the wait before the next attempt.
class SendSpeed {
    static constexpr std::uint64_t step_us = 1000000, first_us = 2000000;
    static constexpr std::uint64_t shortest_hold_us = 10000000, longest_hold_us = 320000000;
    std::uint64_t next_, hold_ = shortest_hold_us;
    unsigned speed_ = 1;

  public:
    static constexpr unsigned maximum = 16;
    // Even a clean link gets no more than this, because small frames prove little
    // about how it handles a large one.
    static constexpr std::uint64_t maximum_bits_per_second = 300000000;
    explicit SendSpeed(std::uint64_t now) : next_(now + first_us) {}
    unsigned speed() const {
        return speed_;
    }
    void tick(std::uint64_t now) {
        if (now < next_)
            return;
        if (speed_ < maximum) {
            speed_ *= 2;
            next_ = now + (speed_ < maximum ? step_us : longest_hold_us);
        } else {
            hold_ = shortest_hold_us; // Clean for long enough to forget old losses.
            next_ = now + longest_hold_us;
        }
    }
    void lost(std::uint64_t now) {
        // Only blame the speed, and wait longer, if it was raised.
        if (speed_ > 1) {
            next_ = now + hold_;
            hold_ = std::min(hold_ * 2, longest_hold_us);
        } else
            next_ = std::max(next_, now + first_us);
        speed_ = 1;
    }
    // Shortens a pacing window of the careful default.
    std::chrono::nanoseconds window(std::chrono::nanoseconds careful, std::size_t bytes) const {
        const std::chrono::nanoseconds shortest(std::uint64_t(bytes) * 8 * 1000000000 /
                                                maximum_bits_per_second);
        return std::min(careful, std::max(careful / speed_, shortest));
    }
};
} // namespace cloudy
