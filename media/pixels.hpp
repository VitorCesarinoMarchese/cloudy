#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
namespace cloudy {
struct Dimensions {
    std::uint32_t width, height;
    bool operator==(const Dimensions &) const = default;
};
inline constexpr Dimensions preview_limit{320, 180};
inline constexpr Dimensions video_limit{1920, 1080};
inline constexpr std::size_t preview_capacity = 320 * 180 * 3;
enum class PixelOrder { rgbx, bgrx };
struct PackedPixels {
    std::span<const std::byte> bytes;
    std::uint32_t width, height, stride;
    PixelOrder order;
};
// The same pixels in GPU memory, described by a borrowed Linux DMA-BUF. The
// visible picture is the width x height area at (x, y) of the whole buffer.
struct DmaBufPixels {
    struct Plane {
        std::uint32_t offset, stride;
    };
    int fd;
    std::uint64_t modifier;
    Dimensions buffer;
    std::uint32_t x, y, width, height;
    std::uint32_t plane_count; // Compressed layouts add metadata planes.
    std::array<Plane, 4> planes;
    PixelOrder order;
};
inline bool valid_pixels(const DmaBufPixels &source) {
    return source.fd >= 0 && source.width && source.height && source.buffer.width <= 4096 &&
           source.buffer.height <= 4096 &&
           std::uint64_t(source.x) + source.width <= source.buffer.width &&
           std::uint64_t(source.y) + source.height <= source.buffer.height &&
           source.plane_count >= 1 && source.plane_count <= source.planes.size() &&
           source.planes[0].stride;
}
// Largest size inside the limit with the source's aspect ratio. Never upscales.
inline Dimensions fit_size(Dimensions source, Dimensions limit) {
    if (!source.width || !source.height)
        return {0, 0};
    if (source.width <= limit.width && source.height <= limit.height)
        return source;
    if (std::uint64_t(source.width) * limit.height >= std::uint64_t(source.height) * limit.width)
        return {limit.width, std::max(1U, static_cast<std::uint32_t>(std::uint64_t(source.height) *
                                                                     limit.width / source.width))};
    return {std::max(1U, static_cast<std::uint32_t>(std::uint64_t(source.width) * limit.height /
                                                    source.height)),
            limit.height};
}
inline Dimensions preview_size(Dimensions source) {
    return fit_size(source, preview_limit);
}
inline bool valid_pixels(const PackedPixels &source) {
    return source.width && source.height && std::uint64_t(source.width) * 4 <= source.stride &&
           std::uint64_t(source.stride) * (source.height - 1) + std::uint64_t(source.width) * 4 <=
               source.bytes.size();
}
inline bool copy_rgb(PackedPixels source, std::span<std::byte> target, Dimensions size) {
    if (!valid_pixels(source) || !size.width || !size.height || size.width > source.width ||
        size.height > source.height || size.width > preview_limit.width ||
        size.height > preview_limit.height ||
        std::uint64_t(size.width) * size.height * 3 > target.size())
        return false;
    for (std::uint32_t y = 0; y < size.height; ++y) {
        const auto row = (std::uint64_t(y) * source.height / size.height) * source.stride;
        for (std::uint32_t x = 0; x < size.width; ++x) {
            const auto from = row + (std::uint64_t(x) * source.width / size.width) * 4;
            const auto to = (std::size_t(y) * size.width + x) * 3;
            target[to] = source.bytes[from + (source.order == PixelOrder::bgrx ? 2 : 0)];
            target[to + 1] = source.bytes[from + 1];
            target[to + 2] = source.bytes[from + (source.order == PixelOrder::bgrx ? 0 : 2)];
        }
    }
    return true;
}
} // namespace cloudy
