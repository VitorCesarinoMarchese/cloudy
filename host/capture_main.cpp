#include "host/capture_main.hpp"
#include "capture/capture.hpp"
#include "capture/frame_clock.hpp"
#include "codec/h264.hpp"
#include "codec/options.hpp"
#include "common/runtime.hpp"
#include "media/raw_frame.hpp"
#include "media/stream_size.hpp"
#ifdef CLOUDY_SOUND
#include "host/shared_sound.hpp"
#endif
#include "platform/udp.hpp"
#include "protocol/packet.hpp"
#include "transport/audience.hpp"
#include "transport/send_frame.hpp"
#include <algorithm>
#include <array>
#include <iostream>
#include <thread>
#include <vector>
int capture_main(int argc, char **argv, bool with_sound, const cloudy::NetworkOptions &network) {
    using namespace cloudy;
    const bool h264 = argc > 1 && std::string_view(argv[1]) == "--h264";
    const auto options = h264 ? encoder_options(argc, argv, video_limit) : EncoderOptions{};
    const bool inter = h264 && options.coding == FrameCoding::inter;
    if (argc < 6 || (!h264 && argc != 6)) {
        std::cerr << "Usage: cloudy-host --capture|--h264 IPv4 PORT SECONDS FPS "
                     "[--size WxH] [--intra] [--codec software|nvidia|vaapi] [--adaptive KBPS] "
                     "[--sound] [--key-file PATH] [--bind IPv4 | --listen]\n";
        return 1;
    }
    const auto destination =
        Endpoint::parse(argv[2], static_cast<std::uint16_t>(number(argv[3], 1, 65535)));
    const auto seconds = number(argv[4], 1, 86400), fps = number(argv[5], 1, h264 ? 60 : 30);
    Audience audience(destination, network, options.bitrate, inter);
    std::vector<std::byte> frame(h264 ? 0 : raw_header_size + preview_capacity);
    std::vector<std::byte> compressed(h264 ? h264_capacity : 0);
    std::unique_ptr<H264Encoder> encoder;
    Dimensions encoder_size{};
    bool encoder_on_gpu = false;
    StreamSize stream_size;
    std::uint64_t encode_us = 0, encoded_bytes = 0;
    // Asked first, so an unusable codec fails before the user picks a screen.
    const auto modifiers = importable_modifiers(options.backend);
    std::cout << "Select a screen in the desktop portal.\n" << std::flush;
    auto capture = open_screen_capture(fps, modifiers);
    audience.start(); // Viewers may come much later than the choice of a screen.
#ifdef CLOUDY_SOUND
    std::unique_ptr<SharedSound> sound;
    if (with_sound)
        try {
            sound = std::make_unique<SharedSound>(open_sound_capture);
            audience.add_sound([&] { return sound->take(); });
            std::cout << "Sound: on\n" << std::flush;
        } catch (const std::exception &error) { // The video is still worth sharing.
            std::cout << "Sound: unavailable, " << error.what() << '\n' << std::flush;
        }
#endif
    // Sound cannot wait as long for a picture as keyframe requests can.
    const std::chrono::milliseconds patience(with_sound ? 5 : 20);
    const auto started = Clock::now(), until = started + std::chrono::seconds(seconds);
    const auto period = std::chrono::nanoseconds(1000000000 / fps);
    FrameClock clock(period, started);
    std::uint64_t frames = 0, packets = 0, timeouts = 0, repeats = 0, keys = 0, id = 0;
    std::uint64_t aged = 0, age_us = 0, age_max_us = 0;
    auto last_sent = started;
    auto frame_started = started;
    auto transmit = [&](std::span<const std::byte> data, std::uint64_t timestamp) {
        if (h264)
            audience.remember(data, id, timestamp);
        packets +=
            send_frame(audience, destination, data, id, timestamp,
                       h264 ? audience.pacing(data.size(), period, clock.due(), frame_started)
                            : std::chrono::nanoseconds{});
        encoded_bytes += data.size();
        last_sent = Clock::now();
    };
    // Encodes with a keyframe when one is due. repeat resends the last picture.
    auto compress = [&](const CapturedFrame *source) {
        if (options.bitrate)
            encoder->set_bitrate(audience.bitrate());
        const bool key = !inter || audience.key_wanted();
        const auto before = now_us();
        const auto size =
            source
                ? std::visit(
                      [&](const auto &pixels) { return encoder->encode(pixels, compressed, key); },
                      source->pixels)
                : encoder->repeat(compressed, key);
        encode_us += now_us() - before;
        ++id;
        if (key || !is_dependent_frame(std::span(compressed).first(size))) {
            audience.key_sent(id);
            ++keys;
        }
        return std::span<const std::byte>(compressed).first(size);
    };
    while (Clock::now() < until) {
        audience.wait_until(std::min(clock.due(), until));
        if (Clock::now() >= until)
            break;
        // A still screen produces no frames. Wake often enough to answer keyframe requests.
        const auto captured = capture->next(frames || with_sound ? patience : std::chrono::milliseconds(100));
        frame_started = Clock::now();
        if (captured) {
            // How old the picture already is. Ignore stamps from an unrelated clock.
            if (const auto age = now_us() - captured->drawn_at_us;
                captured->drawn_at_us && age < 1000000) {
                ++aged;
                age_us += age;
                age_max_us = std::max(age_max_us, age);
            }
            const auto source = std::visit(
                [](const auto &pixels) { return Dimensions{pixels.width, pixels.height}; },
                captured->pixels);
            auto fitted = fit_size(source, h264 ? options.size : preview_limit);
            if (h264) // The smallest size that H.264's halved color planes allow.
                fitted = {std::max(2U, fitted.width), std::max(2U, fitted.height)};
            if (!frames)
                std::cout << "Preview: " << fitted.width << 'x' << fitted.height << " from "
                          << (std::holds_alternative<DmaBufPixels>(captured->pixels)
                                  ? "GPU memory"
                                  : "shared memory")
                          << '\n'
                          << std::flush;
            if (h264) {
                fitted = stream_size.fit(fitted, audience.bitrate());
                const bool on_gpu = std::holds_alternative<DmaBufPixels>(captured->pixels);
                if (!encoder || encoder_size != fitted || encoder_on_gpu != on_gpu) {
                    // NVIDIA's driver 620.85.02 crashes if a new encoder opens before this closes.
                    encoder.reset();
                    encoder = std::make_unique<H264Encoder>(fitted.width, fitted.height, fps,
                                                            options.backend, audience.bitrate(),
                                                            options.coding, on_gpu);
                    encoder_size = fitted;
                    encoder_on_gpu = on_gpu;
                    std::cout << "Encoder: " << encoder->name() << ' ' << fitted.width << 'x'
                              << fitted.height << '\n'
                              << std::flush;
                }
                const auto data = compress(&*captured);
                capture->release(); // Sending can take most of a frame period.
                transmit(data, captured->received_at_us);
            } else {
                const auto bytes = raw_header_size + std::size_t(fitted.width) * fitted.height * 3;
                if (!copy_rgb(std::get<PackedPixels>(captured->pixels),
                              std::span(frame).subspan(raw_header_size), fitted) ||
                    !write_raw_header(std::span(frame).first(bytes), fitted.width, fitted.height))
                    throw std::runtime_error("capture produced an invalid preview layout");
                ++id;
                transmit(std::span(frame).first(bytes), captured->received_at_us);
            }
            ++frames;
            clock.frame(Clock::time_point(std::chrono::microseconds(captured->received_at_us)),
                        std::chrono::microseconds(captured->interval_us), Clock::now());
        } else {
            ++timeouts;
            // Reveals a lost last frame and lets a still picture sharpen.
            if (inter && encoder &&
                (audience.key_wanted() ||
                 Clock::now() - last_sent >= std::chrono::milliseconds(500))) {
                transmit(compress(nullptr), now_us());
                ++repeats;
            }
        }
    }
    const auto stats = capture->statistics();
    std::cout << "Captured: " << frames << " Packets: " << packets
              << " Superseded: " << stats.superseded << " Malformed: " << stats.malformed
              << " Timeouts: " << timeouts << " Bytes: " << encoded_bytes
              << " Encode mean us: " << (frames ? encode_us / (frames + repeats) : 0)
              << " Capture age mean us: " << (aged ? age_us / aged : 0) << " max us: " << age_max_us
              << " Repeated: " << repeats << " Keyframes: " << keys
              << " Resent: " << audience.resent() << '\n';
    audience.print_sessions();
    return frames ? 0 : 1;
}
