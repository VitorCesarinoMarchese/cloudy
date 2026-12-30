#pragma once
#include "protocol/packet.hpp"
#include "protocol/resend.hpp"
#include "transport/reassembly.hpp"
#include <functional>
#include <map>
namespace cloudy {
// Sits before the Reassembler of a stream with dependent frames. It passes complete frames
// on at once and in order. After a loss it asks for the packets again, and holds later
// frames until they arrive or the window ends. A frame it gives up on goes to the
// Reassembler as it is, which then counts the loss.
class ResendBuffer {
    struct Slot {
        std::uint64_t noticed = 0, asked = 0;
        std::uint16_t size = 0;
        std::uint8_t tries = 0;
        bool certain = false; // Something sent later arrived, so it is not just slow.
    };
    struct Frame {
        std::uint64_t seen_at = 0, newest_at = 0;
        std::uint32_t received = 0, highest = 0, recovered = 0;
        bool key = false;
        std::vector<Slot> slots;
        std::vector<std::byte> bytes;
        bool complete() const {
            return !slots.empty() && received == slots.size();
        }
    };
    static constexpr std::size_t max_frames = 64, max_bytes = 16 * 1024 * 1024;
    static constexpr std::uint64_t reorder_us = 3000, tail_us = 40000;
    Statistics &stats_;
    std::uint64_t window_us_, head_ = 0, delay_us_ = 0;
    std::map<std::uint64_t, Frame> frames_; // Frames of which nothing arrived have no slots.
    std::map<std::uint64_t, Slot> absent_;
    std::size_t bytes_ = 0;
    bool started_ = false, broken_ = false;

    std::uint64_t retry_us() const {
        return delay_us_ ? std::clamp<std::uint64_t>(delay_us_ * 3 / 2, 20000, 200000) : 60000;
    }
    template <class Output>
    void pass_on(std::map<std::uint64_t, Frame>::iterator at, const Output &output) {
        auto &frame = at->second;
        head_ = at->first + 1;
        if (frame.complete())
            recovered += frame.recovered;
        for (std::size_t i = 0; i < frame.slots.size(); ++i)
            if (frame.slots[i].size)
                output(std::span<const std::byte>(frame.bytes)
                           .subspan(i * datagram_size, frame.slots[i].size));
        bytes_ -= frame.bytes.size();
        frames_.erase(at);
        absent_.erase(absent_.begin(), absent_.lower_bound(head_));
    }

  public:
    std::uint64_t recovered = 0, requested = 0;
    ResendBuffer(Statistics &stats, std::chrono::microseconds window)
        : stats_(stats), window_us_(static_cast<std::uint64_t>(window.count())) {}
    void reset() {
        frames_.clear();
        absent_.clear();
        bytes_ = 0;
        started_ = broken_ = false;
    }
    // The next frame to pass on. Without it, that is the first one seen.
    void start(std::uint64_t frame) {
        reset();
        head_ = frame;
        started_ = true;
    }
    // is_key looks at a frame's first payload.
    template <class IsKey, class Output>
    void accept(std::span<const std::byte> packet, std::uint64_t now, const IsKey &is_key,
                const Output &output) {
        const auto header = decode(packet);
        if (!header || (started_ && header->frame_id < head_)) {
            output(packet); // Counted as invalid or stale.
            return;
        }
        const auto id = header->frame_id;
        if (!started_)
            start(id);
        if (id - head_ >= max_frames * 4) { // Far too much is missing to ask for it.
            while (!frames_.empty())
                pass_on(frames_.begin(), output);
            absent_.clear();
            head_ = id;
            broken_ = true;
        }
        auto [at, created] = frames_.try_emplace(id);
        auto &frame = at->second;
        if (created) {
            frame.seen_at = now;
            frame.slots.resize(header->packet_count);
            if (const auto gap = absent_.find(id); gap != absent_.end()) {
                frame.seen_at = gap->second.noticed;
                std::ranges::fill(frame.slots, gap->second);
                absent_.erase(gap);
            }
            frame.bytes.resize(std::size_t(header->packet_count) * datagram_size);
            bytes_ += frame.bytes.size();
        }
        if (header->packet_count != frame.slots.size()) {
            ++stats_.invalid;
            return;
        }
        auto &slot = frame.slots[header->packet_index];
        if (slot.size) {
            ++stats_.duplicates;
            return;
        }
        std::ranges::copy(packet, frame.bytes.begin() +
                                      std::ptrdiff_t(header->packet_index * datagram_size));
        slot.size = static_cast<std::uint16_t>(packet.size());
        if (slot.asked && slot.certain)
            ++frame.recovered;
        if (slot.tries == 1) { // Otherwise it is unclear which request was answered.
            const auto delay = std::max<std::uint64_t>(1, now - slot.asked);
            delay_us_ = delay_us_ ? (delay_us_ * 7 + delay) / 8 : delay;
        }
        ++frame.received;
        frame.newest_at = now;
        frame.highest = std::max(frame.highest, header->packet_index);
        if (!header->packet_index)
            frame.key = is_key(packet.subspan(header_size));
        release(now, output);
    }
    // Call regularly, because a window can also end while nothing arrives.
    template <class Output> void release(std::uint64_t now, const Output &output) {
        while (!frames_.empty()) {
            const auto first = frames_.begin();
            const bool present = first->first == head_;
            if (present && first->second.complete()) {
                broken_ = broken_ && !first->second.key;
                pass_on(first, output);
                continue;
            }
            // A complete keyframe makes everything before it unnecessary.
            const auto key = std::ranges::find_if(
                frames_, [](const auto &f) { return f.second.key && f.second.complete(); });
            if (key != frames_.end()) {
                const auto id = key->first;
                while (frames_.begin()->first != id)
                    pass_on(frames_.begin(), output);
                head_ = id;
                continue;
            }
            // Once a frame is lost, only a keyframe is still worth waiting for.
            const bool useful = !broken_ || (present && first->second.key);
            const bool newest = present && frames_.size() == 1;
            if ((useful || newest) && now - first->second.seen_at < window_us_ &&
                frames_.size() <= max_frames && bytes_ <= max_bytes)
                return;
            broken_ = true;
            if (present)
                pass_on(first, output);
            else
                head_ = first->first;
        }
    }
    // What to ask for now. Each packet is asked for again if it does not arrive.
    std::vector<ResendRange> missing(std::uint64_t now) {
        std::vector<ResendRange> result;
        if (frames_.empty())
            return result;
        auto wanted = [&](Slot &slot, bool certain) {
            if (!slot.noticed)
                slot.noticed = now;
            slot.certain |= certain;
            if (slot.asked ? now - slot.asked < retry_us()
                           : certain && now - slot.noticed < reorder_us)
                return false;
            slot.asked = now;
            slot.tries = static_cast<std::uint8_t>(std::min(slot.tries + 1, 255));
            return true;
        };
        const auto last = frames_.rbegin()->first;
        for (auto id = head_; id <= last && result.size() < max_resend_ranges; ++id) {
            const auto at = frames_.find(id);
            if (at == frames_.end()) {
                if (!broken_ && wanted(absent_[id], true)) {
                    result.push_back({id, 0, ResendRange::to_end});
                    ++requested;
                }
                continue;
            }
            auto &frame = at->second;
            if (frame.complete() || (broken_ && !frame.key))
                continue;
            for (std::uint32_t i = 0; i < frame.slots.size(); ++i) {
                auto &slot = frame.slots[i];
                const bool certain = id < last || i < frame.highest;
                if (slot.size || (!certain && now - frame.newest_at < tail_us) ||
                    !wanted(slot, certain))
                    continue;
                ++requested;
                if (!result.empty() && result.back().frame == id && result.back().last + 1 == i)
                    result.back().last = i;
                else if (result.size() < max_resend_ranges)
                    result.push_back({id, i, i});
            }
        }
        return result;
    }
};
} // namespace cloudy
