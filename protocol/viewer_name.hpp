#pragma once
#include "protocol/feedback.hpp"
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>
namespace cloudy {
// What a viewer wants to be called. Hosts from before this ignore it.
inline constexpr std::size_t name_header_size = 8, max_name_size = 128;
// One line of printable text, because hosts print it among their status lines.
inline bool is_viewer_name(std::string_view name) {
    return !name.empty() && name.size() <= max_name_size &&
           std::ranges::none_of(name, [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}
inline std::vector<std::byte> encode_viewer_name(std::string_view name) {
    using feedback_detail::put;
    std::vector<std::byte> out(name_header_size + name.size());
    put(out, 0, 0x4c414642, 4);
    put(out, 4, 1, 2);
    put(out, 6, 5, 2);
    std::ranges::copy(std::as_bytes(std::span(name)), out.begin() + name_header_size);
    return out;
}
// Empty unless valid.
inline std::string decode_viewer_name(std::span<const std::byte> in) {
    using feedback_detail::get;
    if (in.size() <= name_header_size || get(in, 0, 4) != 0x4c414642 || get(in, 4, 2) != 1 ||
        get(in, 6, 2) != 5)
        return {};
    std::string name(in.size() - name_header_size, '\0');
    std::ranges::transform(in.subspan(name_header_size), name.begin(),
                           [](std::byte byte) { return static_cast<char>(byte); });
    return is_viewer_name(name) ? name : std::string{};
}
} // namespace cloudy
