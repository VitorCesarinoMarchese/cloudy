#pragma once
#include "protocol/resend.hpp"
#include "transport/send_frame.hpp"
#include <deque>
namespace cloudy {
// Remembers the last frames, so that lost packets can be sent again.
class SentFrames {
    struct Frame {
        std::uint64_t id, timestamp;
        std::vector<std::byte> bytes;
    };
    static constexpr std::size_t max_frames = 32, max_bytes = 8 * 1024 * 1024;
    // At most half as much again as the stream itself, so that requests can neither flood a
    // full link nor turn the sender against someone else.
    static constexpr std::uint64_t max_credit = 512;
    std::deque<Frame> frames_;
    std::size_t bytes_ = 0;
    std::uint64_t half_credit_ = 128;

  public:
    std::uint64_t resent = 0;
    void add(std::span<const std::byte> frame, std::uint64_t id, std::uint64_t timestamp) {
        std::vector<std::byte> storage;
        while (!frames_.empty() &&
               (frames_.size() >= max_frames || bytes_ + frame.size() > max_bytes)) {
            bytes_ -= frames_.front().bytes.size();
            storage = std::move(frames_.front().bytes);
            frames_.pop_front();
        }
        storage.assign(frame.begin(), frame.end());
        bytes_ += storage.size();
        frames_.push_back({id, timestamp, std::move(storage)});
        half_credit_ = std::min(half_credit_ + packets_in(frame.size()), max_credit);
    }
    template <class Socket>
    void answer(Socket &socket, const Endpoint &destination, std::span<const ResendRange> ranges) {
        for (const auto &range : ranges) {
            const auto frame = std::ranges::find(frames_, range.frame, &Frame::id);
            if (frame == frames_.end())
                continue;
            const auto count = packets_in(frame->bytes.size());
            for (auto i = range.first; i < count && i <= range.last && half_credit_ >= 2; ++i) {
                send_packet(socket, destination, frame->bytes, frame->id, i, frame->timestamp);
                half_credit_ -= 2;
                ++resent;
            }
        }
    }
};
} // namespace cloudy
