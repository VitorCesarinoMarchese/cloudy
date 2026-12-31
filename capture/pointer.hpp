#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>
namespace cloudy {
// A mouse pointer picture, in the three layouts that Windows describes.
enum class PointerKind {
    blended, // BGRA with straight alpha.
    masked,  // BGRX, where a nonzero top byte inverts the screen by the color.
    mono     // One bit per pixel: a mask that keeps the screen, then one that inverts it.
};
struct PointerShape {
    PointerKind kind = PointerKind::blended;
    std::uint32_t width = 0, height = 0, stride = 0; // The visible height, also for mono.
    std::vector<std::byte> bytes;
};
inline bool valid_pointer(const PointerShape &shape) {
    const bool mono = shape.kind == PointerKind::mono;
    return shape.width && shape.height && shape.width <= 1024 && shape.height <= 1024 &&
           shape.stride >= (mono ? (shape.width + 7) / 8 : shape.width * 4) &&
           shape.bytes.size() >= std::size_t(shape.stride) * shape.height * (mono ? 2 : 1);
}
// Draws a pointer into a BGRX picture and can take it out again, so that a pointer that
// moves over a still screen does not need a new picture of that screen.
class PointerPainter {
    std::vector<std::byte> saved_;
    std::size_t offset_ = 0, row_ = 0;

  public:
    void draw(std::span<std::byte> pixels, std::uint32_t width, std::uint32_t height,
              std::uint32_t stride, const PointerShape &shape, std::int32_t x, std::int32_t y) {
        forget();
        const auto left = std::max<std::int64_t>(0, x), top = std::max<std::int64_t>(0, y);
        const auto right = std::min<std::int64_t>(width, std::int64_t(x) + shape.width),
                   bottom = std::min<std::int64_t>(height, std::int64_t(y) + shape.height);
        if (!valid_pointer(shape) || left >= right || top >= bottom)
            return;
        offset_ = static_cast<std::size_t>(top) * stride + static_cast<std::size_t>(left) * 4;
        row_ = static_cast<std::size_t>(right - left) * 4;
        saved_.resize(row_ * static_cast<std::size_t>(bottom - top));
        for (auto line = top; line < bottom; ++line) {
            const auto index = static_cast<std::size_t>(line - top);
            auto *out = pixels.data() + offset_ + index * stride;
            std::memcpy(saved_.data() + index * row_, out, row_);
            const auto *in = shape.bytes.data() + static_cast<std::size_t>(line - y) * shape.stride;
            for (auto column = static_cast<std::size_t>(left - x);
                 column < static_cast<std::size_t>(right - x); ++column, out += 4)
                blend(out, in, column, shape);
        }
    }
    // Puts back what draw() covered.
    void erase(std::span<std::byte> pixels, std::uint32_t stride) {
        for (std::size_t i = 0; row_ && i < saved_.size() / row_; ++i)
            std::memcpy(pixels.data() + offset_ + i * stride, saved_.data() + i * row_, row_);
        forget();
    }
    // For a picture that was replaced as a whole.
    void forget() {
        saved_.clear();
        row_ = 0;
    }

  private:
    static void blend(std::byte *out, const std::byte *in, std::size_t column,
                      const PointerShape &shape) {
        if (shape.kind == PointerKind::mono) {
            const auto bit = std::byte{0x80} >> (column % 8);
            const auto *invert = in + std::size_t(shape.stride) * shape.height;
            const bool keep = std::to_integer<bool>(in[column / 8] & bit),
                       flip = std::to_integer<bool>(invert[column / 8] & bit);
            for (std::size_t i = 0; i < 3; ++i)
                out[i] = (keep ? out[i] : std::byte{0}) ^ (flip ? std::byte{0xff} : std::byte{0});
            return;
        }
        in += column * 4;
        const auto top = std::to_integer<unsigned>(in[3]);
        for (std::size_t i = 0; i < 3; ++i)
            if (shape.kind == PointerKind::masked)
                out[i] = top ? out[i] ^ in[i] : in[i];
            else
                out[i] =
                    static_cast<std::byte>((std::to_integer<unsigned>(in[i]) * top +
                                            std::to_integer<unsigned>(out[i]) * (255 - top) + 127) /
                                           255);
    }
};
} // namespace cloudy
