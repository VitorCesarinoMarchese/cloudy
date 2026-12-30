#include "capture/pointer.hpp"
#include <array>
#include <cstdlib>
#include <stdexcept>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)
using namespace cloudy;
namespace {
constexpr std::uint32_t width = 5, height = 4, stride = 24; // Four bytes of padding per row.
using Picture = std::vector<std::byte>;
Picture screen() {
    Picture result(stride * height);
    for (std::size_t i = 0; i < result.size(); ++i)
        result[i] = static_cast<std::byte>(i + 10);
    return result;
}
std::array<int, 3> pixel(const Picture &picture, std::size_t x, std::size_t y) {
    const auto *at = picture.data() + y * stride + x * 4;
    return {std::to_integer<int>(at[0]), std::to_integer<int>(at[1]), std::to_integer<int>(at[2])};
}
PointerShape shape(PointerKind kind, std::uint32_t w, std::uint32_t h, std::uint32_t row,
                   std::initializer_list<int> bytes) {
    PointerShape result{kind, w, h, row, {}};
    for (const int value : bytes)
        result.bytes.push_back(static_cast<std::byte>(value));
    return result;
}
} // namespace
int main() {
    const auto clean = screen();
    PointerPainter painter;
    // Solid, half see-through, and invisible pixels.
    auto picture = clean;
    const auto blended = shape(PointerKind::blended, 3, 1, 12,
                               {200, 150, 100, 255, 200, 150, 100, 128, 200, 150, 100, 0});
    painter.draw(picture, width, height, stride, blended, 1, 2);
    CHECK((pixel(picture, 1, 2) == std::array{200, 150, 100}));
    const auto below = pixel(clean, 2, 2);
    for (std::size_t i = 0; i < 3; ++i) {
        const int color = std::array{200, 150, 100}[i];
        CHECK(std::abs(pixel(picture, 2, 2)[i] - (color + below[i]) / 2) <= 1);
    }
    CHECK(pixel(picture, 3, 2) == pixel(clean, 3, 2));
    painter.erase(picture, stride);
    CHECK(picture == clean);
    painter.erase(picture, stride); // Nothing is left to put back.
    CHECK(picture == clean);

    // Black, white, untouched, and inverted.
    const auto mono = shape(PointerKind::mono, 4, 1, 1, {0b00110000, 0b01010000});
    painter.draw(picture, width, height, stride, mono, 0, 0);
    CHECK((pixel(picture, 0, 0) == std::array{0, 0, 0}));
    CHECK((pixel(picture, 1, 0) == std::array{255, 255, 255}));
    CHECK(pixel(picture, 2, 0) == pixel(clean, 2, 0));
    for (std::size_t i = 0; i < 3; ++i)
        CHECK(pixel(picture, 3, 0)[i] == 255 - pixel(clean, 3, 0)[i]);
    painter.erase(picture, stride);

    const auto masked = shape(PointerKind::masked, 2, 1, 8, {1, 2, 3, 0, 255, 0, 255, 255});
    painter.draw(picture, width, height, stride, masked, 0, 0);
    CHECK((pixel(picture, 0, 0) == std::array{1, 2, 3}));
    CHECK(pixel(picture, 1, 0)[0] == 255 - pixel(clean, 1, 0)[0]);
    CHECK(pixel(picture, 1, 0)[1] == pixel(clean, 1, 0)[1]);
    painter.erase(picture, stride);

    // Every edge, also entirely outside. Bytes outside the picture must survive.
    PointerShape square{PointerKind::blended, 3, 3, 12, std::vector<std::byte>(36, std::byte{255})};
    for (int y = -4; y <= 5; ++y)
        for (int x = -4; x <= 6; ++x) {
            painter.draw(picture, width, height, stride, square, x, y);
            for (int row = 0; row < int(height); ++row)
                for (int column = 0; column < int(width); ++column) {
                    const bool covered = column >= x && column < x + 3 && row >= y && row < y + 3;
                    const auto at = [&](const Picture &from) {
                        return pixel(from, std::size_t(column), std::size_t(row));
                    };
                    CHECK(at(picture) == (covered ? std::array{255, 255, 255} : at(clean)));
                }
            painter.erase(picture, stride);
            CHECK(picture == clean);
        }

    // A shape that promises more than it has is not drawn.
    square.bytes.pop_back();
    painter.draw(picture, width, height, stride, square, 0, 0);
    CHECK(picture == clean);
}
