#pragma once
#include "media/pixels.hpp"
#include <algorithm>
#include <array>
namespace cloudy {
// Shrinks an adaptive stream that has too few bits for its picture. A keyframe must fit
// in about 133 ms of bitrate. Below half a bit per pixel and second, H.264 cannot do that
// even at its coarsest setting, and leaves most of the picture blank.
class StreamSize {
    struct Scale {
        std::uint32_t numerator, denominator;
    };
    static constexpr std::array<Scale, 4> scales{{{1, 1}, {2, 3}, {1, 2}, {1, 3}}};
    std::size_t step_ = 0;
    static Dimensions scaled(Dimensions full, std::size_t step) {
        const auto [n, d] = scales[step];
        return {std::max(2U, full.width * n / d), std::max(2U, full.height * n / d)};
    }
    static std::uint64_t needed(Dimensions full, std::size_t step) {
        const auto size = scaled(full, step);
        return std::uint64_t(size.width) * size.height / 2;
    }

  public:
    // bitrate is 0 at fixed quality, which never shrinks.
    Dimensions fit(Dimensions full, std::uint32_t bitrate) {
        if (!bitrate)
            return full;
        while (step_ + 1 < scales.size() && bitrate < needed(full, step_))
            ++step_;
        // Each change costs a keyframe, so grow only with half as much again to spare.
        while (step_ && bitrate >= needed(full, step_ - 1) * 3 / 2)
            --step_;
        return step_ ? scaled(full, step_) : full;
    }
};
} // namespace cloudy
