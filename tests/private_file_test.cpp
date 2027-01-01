#include "platform/private_file.hpp"
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace {
void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
template <class Action> bool throws(Action action) {
    try {
        action();
    } catch (const std::exception &) {
        return true;
    }
    return false;
}
} // namespace
int main(int argc, char **argv) {
    try {
        require(argc == 2, "usage: private-file-test DIRECTORY");
        const auto directory = std::filesystem::path(argv[1]) / "private-file-test-files"; // Not the name of this program.
        std::filesystem::remove_all(directory);
        std::filesystem::create_directory(directory);
        const auto path = (directory / "secret").string();
        std::array<std::byte, 32> written{}, read{};
        for (std::size_t i = 0; i < written.size(); ++i)
            written[i] = std::byte(i * 7 + 1);
        cloudy::create_private_file(path, written);
        require(cloudy::read_private_file(path, read) && read == written, "round trip differs");
        require(throws([&] { cloudy::create_private_file(path, read); }), "existing file replaced");
        std::array<std::byte, 31> shorter{};
        std::array<std::byte, 33> longer{};
        require(!cloudy::read_private_file(path, shorter), "accepted a longer file");
        require(!cloudy::read_private_file(path, longer), "accepted a shorter file");
        require(throws([&] { (void)cloudy::read_private_file(path + ".missing", read); }),
                "accepted a missing file");
        const auto open = (directory / "open").string();
        std::ofstream(open, std::ios::binary).write(reinterpret_cast<const char *>(written.data()),
                                                    static_cast<std::streamsize>(written.size()));
#ifndef _WIN32
        std::filesystem::permissions(open, std::filesystem::perms(0644));
        require(!cloudy::read_private_file(open, read), "accepted a readable file");
#endif
        std::filesystem::remove_all(directory);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
