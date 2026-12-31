#include "host/h264_main.hpp"
#include "codec/h264.hpp"
#include "codec/options.hpp"
#include "common/runtime.hpp"
#ifdef CLOUDY_SOUND
#include "host/shared_sound.hpp"
#include "host/test_tone.hpp"
#endif
#include "transport/audience.hpp"
#include "transport/send_frame.hpp"
#include <iostream>
#include <thread>
#include <vector>
int h264_synthetic_main(int argc, char **argv, [[maybe_unused]] bool with_sound,
                        const cloudy::NetworkOptions &network) {
    using namespace cloudy;
    const auto options = encoder_options(argc, argv, preview_limit);
    if (argc < 6)
        throw std::invalid_argument(
            "Usage: cloudy-host --h264-synthetic IPv4 PORT FRAMES FPS "
            "[--size WxH] [--intra] [--codec software|nvidia|vaapi] [--adaptive KBPS] "
            "[--sound] [--key-file PATH] [--bind IPv4 | --listen]");
    const auto destination =
        Endpoint::parse(argv[2], static_cast<std::uint16_t>(number(argv[3], 1, 65535)));
    const auto frames = number(argv[4], 1, 1000000000), fps = number(argv[5], 1, 60);
    const auto [width, height] = options.size;
    const bool inter = options.coding == FrameCoding::inter;
    Audience audience(destination, network, options.bitrate, inter);
    audience.start();
#ifdef CLOUDY_SOUND
    std::unique_ptr<SharedSound> sound;
    if (with_sound) {
        sound = std::make_unique<SharedSound>(
            [](SoundReady ready) { return std::make_unique<TestTone>(std::move(ready)); });
        audience.add_sound([&] { return sound->take(); });
    }
#endif
    H264Encoder encoder(width, height, fps, options.backend, options.bitrate, options.coding);
    std::cout << "Encoder: " << encoder.name() << '\n' << std::flush;
    std::vector<std::byte> rgb(std::size_t(width) * height * 3), encoded(h264_capacity);
    const auto period = std::chrono::nanoseconds(1000000000 / fps);
    auto deadline = Clock::now();
    std::uint64_t packets = 0, encode_us = 0, bytes = 0, keys = 0;
    for (std::uint64_t id = 1; id <= frames; ++id) {
        audience.wait_until(deadline);
        const auto started = Clock::now();
        if (options.bitrate)
            encoder.set_bitrate(audience.bitrate());
        std::fill(rgb.begin(), rgb.end(), std::byte(90 + (id - 1) % 80));
        if (id > 1)
            for (std::size_t i = 0; i < rgb.size(); ++i)
                rgb[i] = std::byte((i * 13 + i / (width * 3) * 17 + id * 7) & 255);
        const auto timestamp = now_us();
        const bool key = !inter || id == 1 || audience.key_wanted();
        const auto size = encoder.encode(rgb, encoded, key);
        encode_us += now_us() - timestamp;
        if (key) {
            audience.key_sent(id);
            ++keys;
        }
        bytes += size;
        audience.remember(std::span(encoded).first(size), id, timestamp);
        packets += send_frame(audience, destination, std::span(encoded).first(size), id, timestamp,
                              audience.pacing(size, period, deadline, started));
        deadline = std::max(deadline + period, Clock::now());
    }
    std::cout << "Encoded: " << frames << " Packets: " << packets << " Bytes: " << bytes
              << " Encode mean us: " << encode_us / frames << " Keyframes: " << keys
              << " Resent: " << audience.resent() << '\n';
    audience.print_sessions();
    return 0;
}
