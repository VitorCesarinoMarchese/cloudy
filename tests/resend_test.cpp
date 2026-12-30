#include "transport/resend_buffer.hpp"
#include "transport/sent_frames.hpp"
#include <stdexcept>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)
using namespace cloudy;
namespace {
struct Wire {
    std::vector<std::vector<std::byte>> packets;
    void send(const Endpoint &, std::span<const std::byte> packet) {
        packets.emplace_back(packet.begin(), packet.end());
    }
};
// Frames of three packets. The first byte says whether it is a keyframe.
struct Link {
    Statistics stats;
    ResendBuffer buffer{stats, std::chrono::milliseconds(250)};
    std::vector<std::pair<std::uint64_t, std::uint32_t>> passed;
    static bool is_key(std::span<const std::byte> payload) {
        return payload[0] == std::byte{1};
    }
    auto output() {
        return [this](std::span<const std::byte> packet) {
            const auto header = decode(packet);
            passed.emplace_back(header->frame_id, header->packet_index);
        };
    }
    void packet(std::uint64_t id, std::uint32_t index, std::uint64_t now, bool key = false) {
        Wire wire;
        std::vector<std::byte> frame(payload_capacity * 2 + 5, std::byte(key));
        send_packet(wire, {}, frame, id, index, 7);
        buffer.accept(wire.packets[0], now, is_key, output());
    }
    void frame(std::uint64_t id, std::uint64_t now, bool key = false) {
        for (std::uint32_t i = 0; i < 3; ++i)
            packet(id, i, now, key);
    }
};
} // namespace
int main() {
    const std::vector<ResendRange> ranges{{5, 1, 3}, {6, 0, ResendRange::to_end}};
    auto wire = encode_resend_request(ranges);
    CHECK(decode_resend_request(wire) == ranges);
    CHECK(decode_resend_request(std::span(wire).first(wire.size() - 1)).empty());
    CHECK(decode_resend_request(std::span(wire).first(resend_header_size)).empty());
    CHECK(!decode_keyframe_request(wire) && !decode_feedback(wire) && !decode_probe(wire));
    wire[17] = std::byte{9}; // First after last.
    CHECK(decode_resend_request(wire).empty());

    { // Without loss nothing waits. One lost packet is asked for, and later frames wait.
        Link link;
        link.buffer.start(1);
        link.frame(1, 0, true);
        CHECK(link.passed.size() == 3);
        link.packet(2, 0, 33000);
        link.packet(2, 2, 33000);
        CHECK(link.buffer.missing(33000).empty()); // It may only be out of order.
        CHECK((link.buffer.missing(37000) == std::vector<ResendRange>{{2, 1, 1}}));
        CHECK(link.buffer.missing(38000).empty());
        link.frame(3, 66000);
        CHECK(link.passed.size() == 3);
        CHECK((link.buffer.missing(100000) == std::vector<ResendRange>{{2, 1, 1}}));
        link.packet(2, 1, 110000);
        CHECK(link.passed.size() == 9 && link.passed.back().first == 3);
        CHECK(link.buffer.recovered == 1);
    }
    { // A frame that vanished whole, and a lost end that nothing follows.
        Link link;
        link.buffer.start(1);
        link.frame(2, 1000);
        link.buffer.missing(1000);
        CHECK((link.buffer.missing(5000) == std::vector<ResendRange>{{1, 0, ResendRange::to_end}}));
        link.frame(1, 20000);
        CHECK(link.passed.size() == 6 && link.buffer.recovered == 3);
        link.packet(3, 0, 33000);
        CHECK(link.buffer.missing(50000).empty());
        CHECK((link.buffer.missing(80000) == std::vector<ResendRange>{{3, 1, 2}}));
        link.packet(3, 1, 90000);
        link.packet(3, 2, 90000);
        CHECK(link.passed.size() == 9);
        CHECK(link.buffer.recovered == 3); // That end may only have been slow.
    }
    { // The window ends: pass on what there is, and wait only for a keyframe.
        Link link;
        link.buffer.start(1);
        link.packet(1, 0, 0);
        link.packet(1, 2, 0);
        link.frame(2, 33000);
        link.buffer.release(249999, link.output());
        CHECK(link.passed.empty());
        link.buffer.release(250000, link.output());
        CHECK(link.passed.size() == 5);
        link.packet(3, 0, 260000);
        link.packet(3, 2, 260000);
        CHECK(link.buffer.missing(270000).empty());
        link.packet(4, 0, 290000, true);
        link.packet(4, 2, 290000, true);
        CHECK(link.passed.size() == 7); // Frame 3 did not hold up frame 4.
        link.buffer.missing(290000);
        CHECK((link.buffer.missing(294000) == std::vector<ResendRange>{{4, 1, 1}}));
        link.packet(4, 1, 310000, true);
        CHECK(link.passed.size() == 10);
        link.packet(5, 0, 330000);
        link.packet(5, 2, 330000);
        link.packet(6, 0, 360000);
        CHECK(link.passed.size() == 10); // Whole again, so losses are worth repairing.
        link.frame(7, 390000, true);
        CHECK(link.passed.size() == 16); // A keyframe makes repairs unnecessary.
    }
    { // A stale packet, a duplicate, and an enormous gap.
        Link link;
        link.buffer.start(10);
        link.packet(9, 0, 0);
        CHECK(link.passed.size() == 1);
        link.packet(10, 0, 0);
        link.packet(10, 0, 0);
        CHECK(link.stats.duplicates == 1);
        link.frame(1000000, 1);
        CHECK(link.passed.size() == 5);
        CHECK(link.buffer.missing(1000000).empty());
    }
    { // The sender answers with the same packets, but only so many of them.
        SentFrames sent;
        Wire out;
        std::vector<std::byte> frame(payload_capacity * 2 + 5, std::byte{4});
        sent.add(frame, 5, 7);
        sent.answer(out, {}, ranges); // Frame 6 is unknown, and packet 3 does not exist.
        CHECK(out.packets.size() == 2 && sent.resent == 2);
        const auto header = decode(out.packets[1]);
        CHECK(header && header->frame_id == 5 && header->packet_index == 2 &&
              header->packet_count == 3 && header->timestamp_us == 7 && header->payload_size == 5);
        for (int i = 0; i < 1000; ++i)
            sent.answer(out, {}, ranges);
        CHECK(sent.resent < 100);
        for (std::uint64_t id = 6; id < 40; ++id)
            sent.add(frame, id, 7);
        out.packets.clear();
        sent.answer(out, {}, ranges); // Too old by now.
        CHECK(out.packets.empty());
    }
}
