#include "platform/udp.hpp"
#include <cstring>
#include <limits>
#include <mswsock.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <winsock2.h>
#include <ws2tcpip.h>
namespace cloudy {
namespace {
[[noreturn]] void fail(const char *operation, int error = WSAGetLastError()) {
    throw std::system_error(error, std::system_category(), operation);
}
// Winsock counts startups per process, so every socket can own one reference.
void start_winsock() {
    WSADATA data{};
    if (const int error = WSAStartup(MAKEWORD(2, 2), &data))
        fail("WSAStartup", error);
}
sockaddr_in native(const Endpoint &endpoint) {
    sockaddr_in result{};
    result.sin_family = AF_INET;
    result.sin_port = htons(endpoint.port);
    std::memcpy(&result.sin_addr, endpoint.address.data(), 4);
    return result;
}
Endpoint portable(const sockaddr_in &address) {
    Endpoint result{};
    result.port = ntohs(address.sin_port);
    std::memcpy(result.address.data(), &address.sin_addr, 4);
    return result;
}
void option(SOCKET socket, int level, int name, int value, const char *operation) {
    if (setsockopt(socket, level, name, reinterpret_cast<const char *>(&value), sizeof(value)))
        fail(operation);
}
// By default an ICMP error for an earlier send makes a later receive fail,
// even for traffic from an unrelated peer. Linux unconnected sockets do not.
void ignore_icmp_errors(SOCKET socket, DWORD control) {
    BOOL report = FALSE;
    DWORD size = 0;
    if (WSAIoctl(socket, control, &report, sizeof(report), nullptr, 0, &size, nullptr, nullptr))
        fail("ignore ICMP errors");
}
int length(std::size_t size) {
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::invalid_argument("UDP buffer too large");
    return static_cast<int>(size);
}
} // namespace
Endpoint Endpoint::parse(std::string_view ip, std::uint16_t port) {
    Endpoint result{};
    result.port = port;
    if (inet_pton(AF_INET, std::string(ip).c_str(), result.address.data()) != 1)
        throw std::invalid_argument("expected an IPv4 address");
    return result;
}
UdpSocket::UdpSocket(const Endpoint &local) {
    start_winsock();
    try {
        fd_ = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0,
                         WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
        if (fd_ == INVALID_SOCKET)
            fail("socket");
        u_long nonblocking = 1;
        if (ioctlsocket(fd_, static_cast<long>(FIONBIO), &nonblocking))
            fail("nonblocking socket");
        option(fd_, SOL_SOCKET, SO_RCVBUF, 256 * 1024, "socket buffer");
        option(fd_, SOL_SOCKET, SO_SNDBUF, 256 * 1024, "socket buffer");
        option(fd_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1, "exclusive port");
        option(fd_, IPPROTO_IP, IP_DONTFRAGMENT, 1, "disable fragmentation");
        ignore_icmp_errors(fd_, SIO_UDP_CONNRESET);
        ignore_icmp_errors(fd_, SIO_UDP_NETRESET);
        const auto address = native(local);
        if (::bind(fd_, reinterpret_cast<const sockaddr *>(&address), sizeof(address)))
            fail("bind");
    } catch (...) {
        if (fd_ != INVALID_SOCKET)
            closesocket(fd_);
        WSACleanup();
        throw;
    }
}
UdpSocket::~UdpSocket() {
    closesocket(fd_);
    WSACleanup();
}
Endpoint UdpSocket::local_endpoint() const {
    sockaddr_in address{};
    int size = sizeof(address);
    if (getsockname(fd_, reinterpret_cast<sockaddr *>(&address), &size))
        fail("getsockname");
    return portable(address);
}
void UdpSocket::send(const Endpoint &destination, std::span<const std::byte> data) const {
    const auto address = native(destination);
    const char *bytes = data.empty() ? "" : reinterpret_cast<const char *>(data.data());
    int sent;
    while ((sent = sendto(fd_, bytes, length(data.size()), 0,
                          reinterpret_cast<const sockaddr *>(&address), sizeof(address))) ==
           SOCKET_ERROR) {
        if (WSAGetLastError() != WSAEWOULDBLOCK)
            fail("sendto");
        // A link slower than the sender fills the send buffer. Wait for it.
        WSAPOLLFD descriptor{fd_, POLLWRNORM, 0};
        const int ready = WSAPoll(&descriptor, 1, 1000);
        if (!ready)
            throw std::runtime_error("the network accepted no data for one second");
        if (ready == SOCKET_ERROR)
            fail("poll");
    }
    if (static_cast<std::size_t>(sent) != data.size())
        throw std::runtime_error("short UDP send");
}
ReceiveResult UdpSocket::receive(std::span<std::byte> buffer, int timeout_ms) const {
    if (timeout_ms < 0)
        throw std::invalid_argument("negative receive timeout");
    WSAPOLLFD descriptor{fd_, POLLRDNORM, 0};
    const int ready = WSAPoll(&descriptor, 1, timeout_ms);
    if (ready == SOCKET_ERROR)
        fail("poll");
    if (!ready)
        return {ReceiveStatus::timeout, 0, {}};
    sockaddr_in address{};
    int size = sizeof(address);
    const int count = recvfrom(fd_, reinterpret_cast<char *>(buffer.data()), length(buffer.size()),
                               0, reinterpret_cast<sockaddr *>(&address), &size);
    if (count == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        if (error == WSAEWOULDBLOCK)
            return {ReceiveStatus::timeout, 0, {}};
        if (error == WSAEMSGSIZE)
            return {ReceiveStatus::truncated, buffer.size(), portable(address)};
        fail("recvfrom", error);
    }
    return {ReceiveStatus::packet, static_cast<std::size_t>(count), portable(address)};
}
} // namespace cloudy
