#pragma once
#include "protocol/feedback.hpp"
#include <algorithm>
#include <vector>
namespace cloudy {
// Packets first through last of a frame. last may lie past the end, because a receiver that
// got none of a frame does not know its length.
struct ResendRange {
    static constexpr std::uint32_t to_end = 0xffff;
    std::uint64_t frame;
    std::uint32_t first, last;
    bool operator==(const ResendRange &) const = default;
};
inline constexpr std::size_t resend_header_size = 8, resend_range_size = 12, max_resend_ranges = 64;
inline std::vector<std::byte> encode_resend_request(std::span<const ResendRange> ranges) {
    using feedback_detail::put;
    ranges = ranges.first(std::min(ranges.size(), max_resend_ranges));
    std::vector<std::byte> out(resend_header_size + ranges.size() * resend_range_size);
    put(out, 0, 0x4c414642, 4);
    put(out, 4, 1, 2);
    put(out, 6, 4, 2);
    auto at = resend_header_size;
    for (const auto &range : ranges) {
        put(out, at, range.frame, 8);
        put(out, at + 8, range.first, 2);
        put(out, at + 10, range.last, 2);
        at += resend_range_size;
    }
    return out;
}
// Empty unless every range is valid.
inline std::vector<ResendRange> decode_resend_request(std::span<const std::byte> in) {
    using feedback_detail::get;
    if (in.size() <= resend_header_size ||
        in.size() > resend_header_size + max_resend_ranges * resend_range_size ||
        (in.size() - resend_header_size) % resend_range_size || get(in, 0, 4) != 0x4c414642 ||
        get(in, 4, 2) != 1 || get(in, 6, 2) != 4)
        return {};
    std::vector<ResendRange> ranges;
    for (auto at = resend_header_size; at < in.size(); at += resend_range_size) {
        ranges.push_back({get(in, at, 8), static_cast<std::uint32_t>(get(in, at + 8, 2)),
                          static_cast<std::uint32_t>(get(in, at + 10, 2))});
        if (ranges.back().first > ranges.back().last)
            return {};
    }
    return ranges;
}
} // namespace cloudy
