#include "protocol/feedback.hpp"
#include "protocol/packet.hpp"
#include "protocol/viewer_name.hpp"
#include <array>
#include <iostream>
#include <stdexcept>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)
int main() {
    using namespace cloudy;
    std::array<std::byte, datagram_size> wire{};
    Header h{0x0102030405060708ULL, 0, 2, 42, payload_capacity};
    encode(h, wire);
    CHECK(wire[0] == std::byte{'L'} && wire[3] == std::byte{'P'});
    CHECK(wire[6] == std::byte{1} && wire[13] == std::byte{8});
    auto p = decode(wire);
    CHECK(p && p->frame_id == h.frame_id && p->timestamp_us == 42);
    CHECK(!decode(std::span(wire).first(33)));
    wire[0] = std::byte{0};
    CHECK(!decode(wire));
    encode(h, wire);
    wire[5] = std::byte{2};
    CHECK(!decode(wire));
    encode(h, wire);
    CHECK(!decode(std::span(wire).first(1199)));
    h.packet_index = 2;
    encode(h, wire);
    CHECK(!decode(wire));
    h.packet_index = 0;
    h.packet_count = 0;
    encode(h, wire);
    CHECK(!decode(wire));
    h.packet_count = max_packets + 1;
    encode(h, wire);
    CHECK(!decode(wire));
    h.packet_count = 2;
    h.payload_size = 1;
    encode(h, wire);
    CHECK(!decode(std::span(wire).first(header_size + 1)));
    h.packet_index = 1;
    encode(h, wire);
    CHECK(decode(std::span(wire).first(header_size + 1)));
    h.packet_count = max_packets;
    h.packet_index = max_packets - 1;
    h.payload_size = max_frame_size - (max_packets - 1) * payload_capacity;
    encode(h, wire);
    CHECK(decode(std::span(wire).first(header_size + h.payload_size)));
    ++h.payload_size;
    encode(h, wire);
    CHECK(!decode(std::span(wire).first(header_size + h.payload_size)));
    auto request = encode_keyframe_request(0x0102030405060708ULL);
    CHECK(is_feedback(request) && !decode(request));
    CHECK(decode_keyframe_request(request) == 0x0102030405060708ULL);
    CHECK(!decode_keyframe_request(std::span(request).first(15)));
    CHECK(!decode_probe(request) && !decode_feedback(request));
    for (const std::size_t changed : {0U, 5U, 7U}) { // Magic, version, kind.
        auto invalid = request;
        invalid[changed] ^= std::byte{4};
        CHECK(!decode_keyframe_request(invalid));
    }
    std::uint32_t random = 17;
    for (int iteration = 0; iteration < 10000; ++iteration) {
        for (auto &byte : wire) {
            random = random * 1664525U + 1013904223U;
            byte = std::byte(random >> 24);
        }
        (void)decode(std::span(wire).first(random % (datagram_size + 1)));
        (void)decode_keyframe_request(std::span(wire).first(random % 33));
    }
    CHECK(decode_viewer_name(encode_viewer_name("Ana Lima")) == "Ana Lima");
    CHECK(decode_viewer_name(encode_viewer_name("")).empty());
    CHECK(decode_viewer_name(encode_viewer_name("Ana\nViewer left: 192.0.2.1:1")).empty());
    CHECK(decode_viewer_name(encode_viewer_name(std::string(max_name_size, 'a'))).size() == max_name_size);
    CHECK(decode_viewer_name(encode_viewer_name(std::string(max_name_size + 1, 'a'))).empty());
    CHECK(!decode_feedback(encode_viewer_name("Ana")));
    std::cout << "protocol checks passed\n";
}
