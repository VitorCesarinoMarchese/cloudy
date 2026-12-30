#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
namespace cloudy {
// Decides when to read the next captured frame. A plain timer keeps whatever offset
// it has from the compositor, so every frame could wait almost a full refresh before
// it is read. When the source runs at a whole multiple of the wanted rate, this clock
// follows the source instead and reads each wanted frame just after it arrives.
class FrameClock {
  public:
    using Time = std::chrono::steady_clock::time_point;
    using Duration = std::chrono::nanoseconds;
    FrameClock(Duration period, Time start) : period_(period), due_(start) {}
    Time due() const {
        return due_;
    }
    // arrived is when the frame reached this process and interval the usual gap
    // between source frames, or 0 if unknown. Call when done with the frame.
    void frame(Time arrived, Duration interval, Time now) {
        if (interval.count() > 0) {
            const auto ratio =
                static_cast<double>(period_.count()) / static_cast<double>(interval.count());
            const auto step = std::round(ratio);
            if (step >= 1 && std::abs(ratio - step) <= step * 0.02) {
                due_ = arrived + interval * static_cast<std::int64_t>(step) + margin;
                return;
            }
        }
        due_ = std::max(due_ + period_, now);
    }

  private:
    static constexpr Duration margin = std::chrono::milliseconds(1); // For late arrivals.
    Duration period_;
    Time due_;
};
} // namespace cloudy
