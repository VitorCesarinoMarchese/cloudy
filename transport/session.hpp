#pragma once
#include "platform/udp.hpp"
#include <memory>
#include <optional>
#include <string>
namespace cloudy {
enum class SessionRole { sender, receiver };
struct NetworkOptions {
    std::string key_file;
    std::optional<Endpoint> peer;
    Endpoint bind{};
    // The viewer reaches out to the host, for networks where only the host can be reached.
    bool viewer_connects = false;
    // address is the command's address: the side that waits listens on it.
    Endpoint local(Endpoint address, SessionRole role) const {
        if (role == SessionRole::sender)
            return viewer_connects ? address : bind;
        return viewer_connects ? Endpoint{} : address;
    }
};
NetworkOptions take_network_options(int &argc, char **argv, SessionRole role);
void generate_session_key(const std::string &path);
class SessionSocket {
    UdpSocket socket_;
    struct State;
    std::unique_ptr<State> state_;
  public:
    SessionSocket(Endpoint local, SessionRole role, const NetworkOptions &options = {});
    ~SessionSocket();
    SessionSocket(const SessionSocket &) = delete;
    SessionSocket &operator=(const SessionSocket &) = delete;
    Endpoint local_endpoint() const;
    bool secured() const;
    std::uint64_t generation() const;
    // The real address on the other end of the current session.
    std::optional<Endpoint> peer() const;
    std::uint64_t rejected() const;
    std::uint64_t unsent() const;
    // Returns once a sender has a session. If the viewer connects, a sender waits for one
    // and keeps using destination as the viewer's name, whatever its real address is.
    void connect(Endpoint destination);
    void service();
    void send(Endpoint destination, std::span<const std::byte> data);
    ReceiveResult receive(std::span<std::byte> buffer, int timeout_ms);
};
} // namespace cloudy
