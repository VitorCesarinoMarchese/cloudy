#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
namespace cloudy {
struct Endpoint {
    std::array<unsigned char, 4> address{};
    std::uint16_t port = 0;
    static Endpoint parse(std::string_view ip, std::uint16_t port);
    bool operator==(const Endpoint &) const = default;
};
enum class ReceiveStatus { packet, timeout, truncated };
// For truncated datagrams, Linux reports the full datagram size. Windows does
// not expose it, so size is the number of bytes that fit in the buffer.
struct ReceiveResult {
    ReceiveStatus status;
    std::size_t size;
    Endpoint peer;
};
#ifdef _WIN32
using NativeSocket = std::uintptr_t; // Winsock SOCKET, without exposing its headers.
#else
using NativeSocket = int;
#endif
class UdpSocket {
    NativeSocket fd_ = static_cast<NativeSocket>(-1);

  public:
    explicit UdpSocket(const Endpoint &local);
    ~UdpSocket();
    UdpSocket(const UdpSocket &) = delete;
    UdpSocket &operator=(const UdpSocket &) = delete;
    Endpoint local_endpoint() const;
    void send(const Endpoint &destination, std::span<const std::byte> data) const;
    ReceiveResult receive(std::span<std::byte> buffer, int timeout_ms) const;
};
} // namespace cloudy
