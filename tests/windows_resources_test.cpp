// LeakSanitizer does not support Windows. Repeats each owner's full lifecycle
// and requires that handles and live heap allocations stop growing instead.
#include "codec/h264.hpp"
#include "platform/private_file.hpp"
#include "platform/udp.hpp"
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <windows.h>
namespace {
struct Usage {
    DWORD handles;
    std::size_t bytes; // Live heap allocations.
};
std::size_t live_heap_bytes() {
    HANDLE heaps[64]{};
    const auto count = GetProcessHeaps(64, heaps);
    if (!count || count > 64)
        throw std::runtime_error("cannot list heaps");
    std::size_t total = 0;
    for (DWORD i = 0; i < count; ++i) {
        PROCESS_HEAP_ENTRY entry{};
        if (!HeapLock(heaps[i]))
            throw std::runtime_error("cannot lock a heap");
        while (HeapWalk(heaps[i], &entry))
            if (entry.wFlags & PROCESS_HEAP_ENTRY_BUSY)
                total += entry.cbData;
        const auto error = GetLastError();
        HeapUnlock(heaps[i]);
        if (error != ERROR_NO_MORE_ITEMS)
            throw std::runtime_error("cannot walk a heap");
    }
    return total;
}
Usage usage() {
    Usage result{};
    if (!GetProcessHandleCount(GetCurrentProcess(), &result.handles) || !result.handles)
        throw std::runtime_error("this system does not report process handles"); // As on Wine.
    result.bytes = live_heap_bytes();
    return result;
}
// A leak adds live allocations in every round. Libraries and the C runtime also
// keep a few late buffers, but those stop. Private bytes would not tell these
// apart: they rise and fall by whole heap segments of several MB.
template <class Cycle> void stable(const char *name, unsigned cycles, Cycle cycle) {
    constexpr unsigned rounds = 6;
    constexpr std::size_t kept_limit = 1024 * 1024;
    Usage warm{}, previous{};
    unsigned grew = 0;
    for (unsigned round = 0; round < rounds; ++round) {
        for (unsigned i = 0; i < cycles; ++i)
            cycle();
        const auto now = usage();
        std::cout << name << " round " << round << ": handles " << now.handles
                  << ", live heap bytes " << now.bytes << '\n';
        if (!round)
            warm = now;
        else if (now.handles > warm.handles)
            throw std::runtime_error(std::string(name) + " left handles open");
        else
            grew += now.bytes > previous.bytes;
        previous = now;
    }
    if (grew == rounds - 1 || previous.bytes > warm.bytes + kept_limit)
        throw std::runtime_error(std::string(name) + " left memory allocated");
}
// Proves that the check notices 48 bytes per cycle, the size of a small leak.
void detects_leaks() {
    std::vector<void *> lost;
    lost.reserve(1200);
    bool detected = false;
    try {
        stable("deliberate leak", 200, [&] { lost.push_back(std::malloc(48)); });
    } catch (const std::runtime_error &) {
        detected = true;
    }
    for (auto *block : lost)
        std::free(block);
    if (!detected)
        throw std::runtime_error("a deliberate leak went unnoticed");
}
} // namespace
int main(int argc, char **argv) {
    using namespace cloudy;
    try {
        if (argc != 2)
            throw std::runtime_error("usage: windows-resources-test DIRECTORY");
        detects_leaks();
        stable("sockets", 4000, [] {
            const UdpSocket socket(Endpoint::parse("127.0.0.1", 0));
            const UdpSocket peer(Endpoint::parse("127.0.0.1", 0));
            const std::byte value{1};
            peer.send(socket.local_endpoint(), {&value, 1});
        });
        const auto path = std::filesystem::path(argv[1]) / "resources-test.key";
        std::filesystem::remove(path);
        stable("private files", 1000, [&] {
            std::vector<std::byte> bytes(32);
            create_private_file(path.string(), bytes);
            if (!read_private_file(path.string(), bytes))
                throw std::runtime_error("private file rejected");
            std::filesystem::remove(path);
        });
        stable("codec", 100, [] {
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
