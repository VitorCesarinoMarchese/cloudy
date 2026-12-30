#pragma once
#include <array>
#include <cstdint>
namespace cloudy {
enum class PlaneLayout { i420, nv12 };
// Decoded BT.601 limited-range 4:2:0 planes, borrowed until the next decode.
struct VideoFrame {
    std::uint32_t width, height;
    PlaneLayout layout;
    std::array<const std::uint8_t *, 3> planes;
    std::array<int, 3> strides;
};
} // namespace cloudy
