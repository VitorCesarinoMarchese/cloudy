#pragma once
#include "common/runtime.hpp"
#include "transport/adaptive_sender.hpp"
#include "transport/session.hpp"
#include <algorithm>
#include <iostream>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>
namespace cloudy {
// Everyone who watches one stream. Each viewer has its own session, congestion control and
// resends, but all get the same encoded video, at the bitrate of the slowest connection.
class Audience {
    struct Viewer {
        std::shared_ptr<SessionSocket> socket;
        AdaptiveSender sender;
        Endpoint peer;
        bool named = false;
        Viewer(std::shared_ptr<SessionSocket> s, Endpoint p, std::uint32_t bitrate, bool dependent)
            : socket(std::move(s)), sender(*socket, p, bitrate, dependent), peer(p) {}
    };
    Endpoint destination_;
    std::uint32_t bitrate_;
    bool dependent_;
    std::shared_ptr<SessionSocket> direct_;
    std::unique_ptr<SessionListener> listener_;
    std::vector<std::unique_ptr<Viewer>> viewers_;
    std::uint64_t sessions_ = 0, rejected_ = 0, unsent_ = 0, resent_ = 0; // Of those who left.

    void add(std::shared_ptr<SessionSocket> socket, Endpoint peer) {
        // Joining must not lower the quality for the others. A slow newcomer soon does.
        const auto start = bitrate();
        viewers_.push_back(std::make_unique<Viewer>(std::move(socket), peer, start, dependent_));
    }
    static void announce(std::string_view what, const Endpoint &peer, std::string_view name = {}) {
        const auto &a = peer.address;
        std::cout << "Viewer " << what << ": " << int(a[0]) << '.' << int(a[1]) << '.'
                  << int(a[2]) << '.' << int(a[3]) << ':' << peer.port
                  << (name.empty() ? "" : " ") << name << '\n'
                  << std::flush;
    }
    void admit() {
        if (!listener_)
            return;
        listener_->service();
        while (auto socket = listener_->accept()) {
            const auto peer = *socket->peer();
            add(std::move(socket), peer);
            announce("joined", peer);
        }
    }
    void poll() {
        admit();
        for (auto &viewer : viewers_)
            viewer->sender.poll();
        if (!listener_)
            return; // Keeps trying to reach its only viewer.
        for (auto &viewer : viewers_)
            if (!viewer->named && !viewer->sender.name().empty()) {
                viewer->named = true;
                announce("named", viewer->peer, viewer->sender.name());
            }
        std::erase_if(viewers_, [&](const auto &viewer) {
            if (viewer->socket->peer())
                return false;
            sessions_ += viewer->socket->generation();
            rejected_ += viewer->socket->rejected();
            unsent_ += viewer->socket->unsent();
            resent_ += viewer->sender.resent();
            announce("left", viewer->peer);
            return true;
        });
    }
    std::uint64_t total(std::uint64_t left, auto count) const {
        for (const auto &viewer : viewers_)
            left += count(*viewer);
        return left;
    }

  public:
    // Reaches out to destination, or with viewer_connects lets viewers reach out to it.
    Audience(Endpoint destination, const NetworkOptions &network, std::uint32_t bitrate = 0,
             bool dependent_frames = false)
        : destination_(destination), bitrate_(bitrate), dependent_(dependent_frames) {
        const auto local = network.local(destination, SessionRole::sender);
        if (network.viewer_connects) {
            listener_ = std::make_unique<SessionListener>(local, network);
            return;
        }
        direct_ = std::make_shared<SessionSocket>(local, SessionRole::sender, network);
        direct_->connect(destination);
    }
    // Returns once there is someone to send to.
    void start() {
        if (!listener_) {
            add(direct_, destination_);
            return;
        }
        std::cout << "Waiting for a viewer.\n" << std::flush;
        while (viewers_.empty()) {
            poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    // Serves the connections until then.
    void wait_until(Clock::time_point deadline) {
        if (!listener_ && viewers_.front()->sender.one_way()) {
            std::this_thread::sleep_until(deadline);
            return;
        }
        do {
            poll();
            if (Clock::now() >= deadline)
                break;
            std::this_thread::sleep_until(
                std::min(deadline, Clock::now() + std::chrono::milliseconds(5)));
        } while (true);
    }
    // What everyone's connection can carry. Someone who stopped answering probably left, so
    // that connection counts only if nobody else answers either.
    std::uint32_t bitrate() const {
        std::optional<std::uint32_t> answering, any;
        for (const auto &viewer : viewers_) {
            const auto bitrate = viewer->sender.bitrate();
            any = std::min(any.value_or(bitrate), bitrate);
            if (viewer->sender.answering())
                answering = std::min(answering.value_or(bitrate), bitrate);
        }
        return answering.value_or(any.value_or(bitrate_));
    }
    bool key_wanted() const {
        return std::ranges::any_of(viewers_,
                                   [](const auto &viewer) { return viewer->sender.key_wanted(); });
    }
    void key_sent(std::uint64_t frame) {
        for (auto &viewer : viewers_)
            viewer->sender.key_sent(frame);
    }
    void remember(std::span<const std::byte> frame, std::uint64_t id, std::uint64_t timestamp) {
        for (auto &viewer : viewers_)
            viewer->sender.remember(frame, id, timestamp);
    }
    // The most careful of the viewers' pacing windows.
    std::chrono::nanoseconds pacing(std::size_t bytes, std::chrono::nanoseconds period,
                                    Clock::time_point due, Clock::time_point started) const {
        std::chrono::nanoseconds longest{};
        for (const auto &viewer : viewers_)
            longest = std::max(longest, viewer->sender.pacing(bytes, period, due, started));
        return longest;
    }
    // Looks like a socket to send_frame, but sends to everyone.
    void send(const Endpoint &, std::span<const std::byte> data) {
        if (listener_)
            listener_->service();
        for (auto &viewer : viewers_)
            viewer->socket->send(viewer->peer, data);
    }
    std::uint64_t resent() const {
        return total(resent_, [](const Viewer &viewer) { return viewer.sender.resent(); });
    }
    void print_sessions() const {
        if (!listener_ && !direct_->secured())
            return;
        std::cout << "Sessions: "
                  << total(sessions_, [](const Viewer &v) { return v.socket->generation(); })
                  << " Security rejected: "
                  << total(rejected_ + (listener_ ? listener_->rejected() : 0),
                           [](const Viewer &v) { return v.socket->rejected(); })
                  << " Unsent: "
                  << total(unsent_, [](const Viewer &v) { return v.socket->unsent(); }) << '\n';
    }
};
} // namespace cloudy
