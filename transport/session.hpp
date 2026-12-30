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
    // The parent decides who gets video, with lines on standard input.
    bool parent_allows = false;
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
    struct State;
    struct Inbox;
    std::shared_ptr<UdpSocket> socket_;
    std::unique_ptr<State> state_;
    std::unique_ptr<Inbox> inbox_; // If a listener owns the socket, it delivers here.
    friend class SessionListener;
    SessionSocket(std::shared_ptr<UdpSocket> socket, std::unique_ptr<State> state);
    ReceiveResult next(std::span<std::byte> buffer, int timeout_ms);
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
    // Returns once a sender has a session. If the viewer connects, senders come from a
    // SessionListener instead.
    void connect(Endpoint destination);
    void service();
    void send(Endpoint destination, std::span<const std::byte> data);
    ReceiveResult receive(std::span<std::byte> buffer, int timeout_ms);
};
// Lets viewers that prove they have the key connect to one address, each with its own session.
class SessionListener {
    struct State;
    std::unique_ptr<State> state_;
  public:
    static constexpr std::size_t max_viewers = 8;
    SessionListener(Endpoint local, const NetworkOptions &options);
    ~SessionListener();
    // Reads what arrived, for its own handshakes and for every session it handed out.
    void service();
    // The next viewer that finished its handshake, if any. Its session ends with the pointer.
    std::shared_ptr<SessionSocket> accept();
    std::uint64_t rejected() const;
};
} // namespace cloudy
