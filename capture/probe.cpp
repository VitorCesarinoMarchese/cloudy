#include "capture/capture.hpp"
#include "common/runtime.hpp"
#include <fstream>
#include <iostream>
#include <vector>
int main(int argc, char **argv) {
    try {
        if (argc != 2 && argc != 3) {
            std::cerr << "Usage: cloudy-capture-probe SECONDS [OUTPUT.ppm]\n";
            return 1;
        }
        const auto seconds = cloudy::number(argv[1], 1, 3600);
        std::cout << "Select a screen in the desktop portal.\n" << std::flush;
        auto capture = cloudy::open_screen_capture(30);
        std::vector<std::byte> pixels(cloudy::preview_capacity);
        const auto start = cloudy::now_us();
        std::uint64_t frames = 0, changes = 0, previous = 0;
        while (cloudy::now_us() - start < std::uint64_t(seconds) * 1000000) {
            if (auto frame = capture->next(std::chrono::milliseconds(100))) {
                const auto &source = std::get<cloudy::PackedPixels>(frame->pixels);
                const auto preview = cloudy::preview_size({source.width, source.height});
                if (!cloudy::copy_rgb(source, pixels, preview))
                    throw std::runtime_error("cannot convert captured pixels");
                if (!frames)
                    std::cout << "Preview: " << preview.width << 'x' << preview.height << '\n'
                              << std::flush;
                const auto size = std::size_t(preview.width) * preview.height * 3;
                std::uint64_t fingerprint = 14695981039346656037ULL;
                for (const auto byte : std::span(pixels).first(size))
                    fingerprint =
                        (fingerprint ^ std::to_integer<unsigned>(byte)) * 1099511628211ULL;
                if (frames && previous != fingerprint)
                    ++changes;
                previous = fingerprint;
                if (!frames && argc == 3) {
                    std::ofstream image(argv[2], std::ios::binary | std::ios::trunc);
                    image << "P6\n" << preview.width << ' ' << preview.height << "\n255\n";
                    image.write(reinterpret_cast<const char *>(pixels.data()),
                                static_cast<std::streamsize>(size));
                    image.close();
                    if (!image)
                        throw std::runtime_error("cannot write capture snapshot");
                }
                ++frames;
            }
        }
        const auto stats = capture->statistics();
        std::cout << "Captured: " << frames << " Superseded: " << stats.superseded
                  << " Malformed: " << stats.malformed << " Changed: " << changes << '\n';
        if (!frames)
            return 1;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
