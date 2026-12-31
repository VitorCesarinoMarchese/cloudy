#include "capture/voice_apps.hpp"
#include "media/sound_buffer.hpp"
#include "protocol/packet.hpp"
#include "protocol/sound.hpp"
#include <iostream>
#include <numbers>
#include <stdexcept>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)
using namespace cloudy;
namespace {
void tone(std::span<float> out, std::uint64_t &frame) {
    for (std::size_t i = 0; i < out.size(); i += 2, ++frame)
        out[i] = out[i + 1] = static_cast<float>(
            0.5 * std::sin(2 * std::numbers::pi * 440 * static_cast<double>(frame) / sound_rate));
}
double loudness(std::span<const float> samples) {
    double sum = 0;
    for (const auto sample : samples)
        sum += static_cast<double>(sample) * sample;
    return std::sqrt(sum / static_cast<double>(samples.size()));
}
void packets() {
    const std::vector<std::byte> block(200, std::byte{7}), previous(100, std::byte{9});
    const auto wire = encode_sound({5, block, previous});
    const auto packet = decode_sound(wire);
    CHECK(packet && packet->sequence == 5 && std::ranges::equal(packet->block, block) &&
          std::ranges::equal(packet->previous, previous));
    CHECK(is_feedback(wire) && !decode(wire) && !decode_probe(wire)); // Old viewers skip it.
    CHECK(decode_sound(encode_sound({1, block, {}}))->previous.empty());
    CHECK(!decode_sound(encode_sound({0, block, {}})) &&
          !decode_sound(encode_sound({1, {}, block})));
    CHECK(!decode_sound(std::span(wire).first(sound_header_size + 199)));
    CHECK(!decode_sound(encode_sound({1, std::vector<std::byte>(max_sound_block + 1), {}})));
    CHECK(sound_header_size + 2 * max_sound_block <= datagram_size);
    CHECK(!decode_sound(encode_keyframe_request(1)));
    SoundDecoder decoder;
    std::array<float, sound_block> samples;
    std::array<std::byte, 600> noise{};
    std::uint32_t random = 17;
    for (int i = 0; i < 20000; ++i) { // Damaged packets must not crash anything.
        for (auto &byte : noise)
            byte = std::byte((random = random * 1664525U + 1013904223U) >> 24);
        const auto data = std::span(noise).first(random % noise.size());
        (void)decode_sound(data);
        (void)decoder.decode(data, samples);
    }
}
void codec() {
    SoundEncoder encoder;
    SoundDecoder decoder;
    std::array<float, sound_block> in, out;
    std::uint64_t frame = 0;
    std::size_t largest = 0;
    for (int i = 0; i < 200; ++i) {
        tone(in, frame);
        const auto data = encoder.encode(in);
        largest = std::max(largest, data.size());
        CHECK(decoder.decode(data, out));
    }
    CHECK(largest <= max_sound_block && std::abs(loudness(out) - loudness(in)) < 0.02);
    decoder.conceal(out);
    CHECK(loudness(out) > 0.1);
}
// Runs a sender with the given clock error against a player that asks for 1024 frames.
struct Run {
    SoundBuffer buffer;
    std::uint64_t now = 1000000, frame = 0, silent = 0;
    double due = 1000000, waiting = 0;
    float before = 0, jump = 0;
    std::uint64_t next_play = 1000000;
    std::vector<float> held;
    void step(double sender_speed, bool holding = false, bool sending = true) {
        std::array<float, sound_block> block;
        while (due <= static_cast<double>(now)) {
            if (sending) {
                tone(block, frame);
                held.insert(held.end(), block.begin(), block.end());
            }
            due += 10000 / sender_speed;
        }
        if (!holding && !held.empty()) {
            buffer.add(held, now);
            held.clear();
        }
        if (now >= next_play) {
            std::array<float, 2048> out;
            buffer.play(out, now);
            next_play += 21333;
            silent += loudness(out) < 0.2;
            for (std::size_t i = 0; i < out.size(); i += 2) {
                jump = std::max(jump, std::abs(out[i] - before));
                before = out[i];
            }
        }
        now += 1000;
    }
};
void clocks() {
    for (const double speed : {0.9995, 1.0, 1.0005}) { // Far worse than real sound cards.
        Run run;
        for (int ms = 0; ms < 2000; ++ms)
            run.step(speed);
        run.silent = 0;
        for (int ms = 0; ms < 120000; ++ms)
            run.step(speed);
        CHECK(run.buffer.stats().gaps == 0 && run.buffer.stats().dropped_ms == 0);
        CHECK(run.silent == 0 && run.buffer.waiting_ms() < 80);
        CHECK(run.jump < 0.035F); // The steepest that this tone gets, so no clicks.
    }
}
void trouble() {
    Run run;
    for (int ms = 0; ms < 5000; ++ms)
        run.step(1);
    const auto before = run.buffer.reserve_ms();
    for (int ms = 0; ms < 20000; ++ms) // The network holds sound back for 80 ms at a time.
        run.step(1, ms % 1000 < 80);
    CHECK(run.buffer.stats().gaps > 0 && run.buffer.reserve_ms() > before);
    const auto gaps = run.buffer.stats().gaps;
    for (int ms = 0; ms < 20000; ++ms)
        run.step(1, ms % 1000 < 80);
    CHECK(run.buffer.stats().gaps == gaps); // Prepared for it by now.
    const auto prepared = run.buffer.reserve_ms();
    for (int ms = 0; ms < 5000; ++ms) // A paused app is no reason to wait longer.
        run.step(1, false, ms % 2000 < 1000);
    CHECK(run.buffer.stats().gaps == gaps && run.buffer.reserve_ms() <= prepared);
    for (int ms = 0; ms < 60000; ++ms)
        run.step(1);
    CHECK(run.buffer.reserve_ms() < prepared && run.buffer.stats().gaps == gaps);
    for (int ms = 0; ms < 5000; ++ms) // After a long stall, all at once.
        run.step(1, ms < 1000);
    CHECK(run.buffer.stats().dropped_ms > 500 && run.buffer.waiting_ms() < 150);
}
void volume() {
    Run run;
    for (int ms = 0; ms < 1000; ++ms)
        run.step(1);
    run.buffer.set_volume(0);
    run.silent = 0;
    for (int ms = 0; ms < 1000; ++ms)
        run.step(1);
    CHECK(run.silent >= 45 && run.jump < 0.035F);
}
void voice_apps() {
    for (const auto *name : {"Discord", "DiscordCanary", "com.discordapp.Discord",
                             "WEBRTC VoiceEngine", "vesktop.bin", "mumble"})
        CHECK(is_voice_app(name));
    for (const auto *name : {"", "Firefox", "Cuphead.exe", "spotify", "Counter-Strike 2"})
        CHECK(!is_voice_app(name));
}
} // namespace
int main() {
    packets();
    codec();
    clocks();
    trouble();
    volume();
    voice_apps();
    std::cout << "sound checks passed\n";
}
