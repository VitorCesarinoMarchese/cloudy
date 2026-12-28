// LeakSanitizer does not support Windows. Repeats each owner's full lifecycle
// and requires a stable handle count and bounded private memory instead.
#include "codec/h264.hpp"
#include "platform/private_file.hpp"
#include "platform/udp.hpp"
#include <windows.h>
#include <psapi.h>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
namespace {
struct Usage {
    DWORD handles;
    std::size_t bytes;
};
Usage usage() {
    Usage result{};
    PROCESS_MEMORY_COUNTERS_EX memory{};
    if (!GetProcessHandleCount(GetCurrentProcess(), &result.handles) ||
        !GetProcessMemoryInfo(GetCurrentProcess(),
                              reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&memory), sizeof(memory)))
        throw std::runtime_error("cannot read process usage");
    result.bytes = memory.PrivateUsage;
    if (!result.handles || !result.bytes) // Wine reports zero and would always pass.
        throw std::runtime_error("this system does not report process usage");
    return result;
}
template <class Cycle> void stable(const char *name, unsigned cycles, Cycle cycle) {
    for (unsigned i = 0; i < cycles / 4; ++i)
        cycle(); // Warm caches and lazily loaded libraries.
    const auto before = usage();
    for (unsigned i = 0; i < cycles; ++i)
        cycle();
    const auto after = usage();
    const auto growth = after.bytes > before.bytes ? after.bytes - before.bytes : 0;
    std::cout << name << ": handles " << before.handles << " -> " << after.handles
              << ", private bytes growth " << growth << '\n';
    // Allows allocator noise. Small leaks show only in the longer socket loop.
    if (after.handles > before.handles + 2 || growth > 512 * 1024)
        throw std::runtime_error(std::string(name) + " resources grew");
}
} // namespace
int main(int argc, char **argv) {
    using namespace cloudy;
    try {
        if (argc != 2)
            throw std::runtime_error("usage: windows-resources-test DIRECTORY");
        stable("sockets", 20000, [] {
            const UdpSocket socket(Endpoint::parse("127.0.0.1", 0));
            const UdpSocket peer(Endpoint::parse("127.0.0.1", 0));
            const std::byte value{1};
            peer.send(socket.local_endpoint(), {&value, 1});
        });
        const auto path = std::filesystem::path(argv[1]) / "resources-test.key";
        std::filesystem::remove(path);
        stable("private files", 4000, [&] {
            std::vector<std::byte> bytes(32);
            create_private_file(path.string(), bytes);
            if (!read_private_file(path.string(), bytes))
                throw std::runtime_error("private file rejected");
            std::filesystem::remove(path);
        });
        stable("codec", 200, [] {
            std::vector<std::byte> rgb(320 * 180 * 3), encoded(h264_capacity);
            H264Encoder encoder(320, 180, 30);
            H264Decoder decoder;
            const auto size = encoder.encode(rgb, encoded);
            if (!decoder.decode(std::span(encoded).first(size), rgb))
                throw std::runtime_error("decode failed");
        });
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
