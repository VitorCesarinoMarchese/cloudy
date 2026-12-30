#pragma once
#include "common/runtime.hpp"
#include "platform/udp.hpp"
#include "protocol/packet.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <thread>
namespace cloudy {
inline std::uint32_t packets_in(std::size_t frame_size) {
    return static_cast<std::uint32_t>((frame_size + payload_capacity - 1) / payload_capacity);
}
template <class Socket>
inline void send_packet(Socket &socket, const Endpoint &destination,
                        std::span<const std::byte> frame, std::uint64_t id, std::uint32_t index,
                        std::uint64_t timestamp) {
    std::array<std::byte, datagram_size> wire{};
    const auto offset = std::size_t(index) * payload_capacity;
    const auto length =
        static_cast<std::uint32_t>(std::min<std::size_t>(payload_capacity, frame.size() - offset));
    encode(Header{id, index, packets_in(frame.size()), timestamp, length}, wire);
    std::copy_n(frame.data() + offset, length, wire.data() + header_size);
    socket.send(destination, std::span(wire).first(header_size + length));
}
template <class Socket>
inline std::uint32_t
send_frame(Socket &socket, const Endpoint &destination, std::span<const std::byte> frame,
           std::uint64_t id, std::uint64_t timestamp, std::chrono::nanoseconds pacing_window = {}) {
    if (frame.empty() || frame.size() > max_frame_size || pacing_window.count() < 0)
        throw std::invalid_argument("invalid transport frame size");
    const auto count = packets_in(frame.size());
    // Sleeping for less than about 1 ms is unreliable, especially on Windows, and
    // costs one wakeup per packet. Pace closer spacing as small bursts instead.
    const auto spacing = pacing_window / count;
    const std::chrono::nanoseconds tick = std::chrono::milliseconds(1);
    const auto burst =
        spacing.count()
            ? static_cast<std::uint32_t>((tick.count() + spacing.count() - 1) / spacing.count())
            : count;
    const auto interval = spacing * burst;
    auto next = Clock::now() + interval;
    for (std::uint32_t index = 0; index < count; ++index) {
        if (index && index % burst == 0) {
            std::this_thread::sleep_until(next);
            // Keep to the schedule so that late wakeups do not add up, but never send
            // more than one burst early to catch up after a long stall.
            next = std::max(next + interval, Clock::now());
        }
        send_packet(socket, destination, frame, id, index, timestamp);
    }
    return count;
}
} // namespace cloudy
