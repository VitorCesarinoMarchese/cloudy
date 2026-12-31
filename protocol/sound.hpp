#pragma once
#include "protocol/feedback.hpp"
#include <algorithm>
#include <optional>
#include <vector>
namespace cloudy {
// One block of sound, and the one before it again in case that packet got lost. Viewers from
// before this ignore it.
struct SoundPacket {
    std::uint64_t sequence;
    std::span<const std::byte> block, previous; // previous may be empty.
};
inline constexpr std::size_t sound_header_size = 18, max_sound_block = 500;
inline std::vector<std::byte> encode_sound(const SoundPacket &packet) {
    using feedback_detail::put;
    std::vector<std::byte> out(sound_header_size + packet.block.size() + packet.previous.size());
    put(out, 0, 0x4c414642, 4);
    put(out, 4, 1, 2);
    put(out, 6, 6, 2);
    put(out, 8, packet.sequence, 8);
    put(out, 16, packet.block.size(), 2);
    const auto rest = std::ranges::copy(packet.block, out.begin() + sound_header_size).out;
    std::ranges::copy(packet.previous, rest);
    return out;
}
// Points into in.
inline std::optional<SoundPacket> decode_sound(std::span<const std::byte> in) {
    using feedback_detail::get;
    if (in.size() <= sound_header_size || get(in, 0, 4) != 0x4c414642 || get(in, 4, 2) != 1 ||
        get(in, 6, 2) != 6)
        return {};
    const auto sequence = get(in, 8, 8);
    const auto size = static_cast<std::size_t>(get(in, 16, 2));
    const auto blocks = in.subspan(sound_header_size);
    if (!sequence || !size || size > blocks.size() || size > max_sound_block ||
        blocks.size() - size > max_sound_block)
        return {};
    return SoundPacket{sequence, blocks.first(size), blocks.subspan(size)};
}
} // namespace cloudy
