#pragma once
#include "common/runtime.hpp"
#include "transport/rate_control.hpp"
#include "transport/send_speed.hpp"
#include "transport/sent_frames.hpp"
#include "transport/session.hpp"
#include <iomanip>
#include <iostream>
#include <random>
#include <thread>
namespace cloudy {
class AdaptiveSender {
    SessionSocket &socket_;
    Endpoint destination_;
    std::optional<RateControl> control_;
    SendSpeed speed_{now_us()};
    SentFrames sent_;
    std::uint64_t generation_;
    std::uint64_t key_frame_ = 0, key_sent_us_ = 0;
    bool listen_, key_wanted_ = false;
    void synchronize() {
        if (socket_.generation() != generation_) {
            generation_ = socket_.generation();
            key_wanted_ = true; // A new receiver has no reference picture.
            name_viewer();
            if (control_)
                control_.emplace(control_->bitrate(), session(), now_us());
        }
    }
    void name_viewer() const {
        if (const auto peer = socket_.peer()) {
            const auto &a = peer->address;
            std::cout << "Viewer: " << int(a[0]) << '.' << int(a[1]) << '.' << int(a[2]) << '.'
                      << int(a[3]) << '\n'
                      << std::flush;
        }
    }
    static std::uint64_t session() {
        std::random_device random;
        return ((std::uint64_t(random()) << 32) | random()) | 1;
    }
    void reject() {
        if (control_)
            ++control_->rejected;
    }
    void report() const {
        const auto &c = *control_;
        std::cout << std::fixed << std::setprecision(2) << "Feedback: " << c.reports
                  << " RTT us: " << c.rtt_us << " Packet loss: " << c.packet_loss
                  << "% Frame loss: " << c.frame_loss << "% Receive Mbps: " << c.throughput_mbps
                  << " Target kbps: " << c.bitrate() / 1000
                  << " Feedback age ms: " << c.feedback_age(now_us()) / 1000
                  << " Rejected feedback: " << c.rejected << '\n'
                  << std::flush;
    }

  public:
    // dependent_frames keeps servicing the socket for keyframe requests.
    AdaptiveSender(SessionSocket &socket, Endpoint destination, std::uint32_t bitrate,
                   bool dependent_frames = false)
        : socket_(socket), destination_(destination), generation_(socket.generation()),
          listen_(dependent_frames) {
        if (bitrate)
            control_.emplace(bitrate, session(), now_us());
        name_viewer();
    }
    std::uint32_t bitrate() const {
        return control_ ? control_->bitrate() : 0;
    }
    // Keeps a frame in case the receiver asks for some of it again.
    void remember(std::span<const std::byte> frame, std::uint64_t id, std::uint64_t timestamp) {
        if (listen_) // Without dependent frames, the next frame repairs a loss.
            sent_.add(frame, id, timestamp);
    }
    std::uint64_t resent() const {
        return sent_.resent;
    }
    // True when the next frame must be a keyframe.
    bool key_wanted() const {
        return key_wanted_;
    }
    void key_sent(std::uint64_t frame) {
        key_wanted_ = false;
        key_frame_ = frame;
        key_sent_us_ = now_us();
    }
    // Spreads a frame over time without lowering the frame rate. started is when
    // work on this frame began and due when it was scheduled; the next frame is
    // assumed to need as long to encode, plus 2 ms for late wakeups. Only a keyframe that is large
    // for the target bitrate may run past it, at 1.5 times that bitrate, but it finishes before
    // receivers expire it.
    // SendSpeed then shortens the result on links that prove clean.
    std::chrono::nanoseconds pacing(std::size_t bytes, std::chrono::nanoseconds period,
                                    Clock::time_point due, Clock::time_point started) const {
        using std::chrono::milliseconds, std::chrono::nanoseconds;
        const auto usual = std::min(period * 3 / 4, nanoseconds(milliseconds(25)));
        const auto now = Clock::now();
        const nanoseconds available =
            std::max(due, started) + period - now - (now - started) - milliseconds(2);
        const auto fitting = std::clamp(available, std::min(usual, period / 4), usual);
        if (!control_ && !listen_)
            return fitting; // Without any replies, a loss would go unnoticed.
        if (!control_ || !listen_)
            return speed_.window(fitting, bytes);
        const nanoseconds needed(std::uint64_t(bytes) * 8 * 1000000000 / 3 * 2 / bitrate());
        return speed_.window(needed > period ? std::min(needed, nanoseconds(milliseconds(60)))
                                             : std::min(needed, fitting),
                             bytes);
    }
    void wait_until(Clock::time_point deadline) {
        if (!control_ && !socket_.secured() && !listen_) {
            std::this_thread::sleep_until(deadline);
            return;
        }
        do {
            socket_.service();
            synchronize();
            if (control_ || listen_) {
                speed_.tick(now_us());
                if (control_) {
                    auto now = now_us();
                    const auto before = control_->bitrate();
                    control_->tick(now);
                    if (before != control_->bitrate())
                        report();
                    if (auto probe = control_->probe(now))
                        socket_.send(destination_, encode_probe(*probe));
                }
                // A flooded control socket cannot indefinitely delay the next video frame.
                for (unsigned i = 0; i < 32; ++i) {
                    std::array<std::byte, datagram_size> wire{};
                    const auto received = socket_.receive(wire, 0);
                    synchronize();
                    if (received.status == ReceiveStatus::timeout)
                        break;
                    if (received.status != ReceiveStatus::packet || received.peer != destination_) {
                        reject();
                        continue;
                    }
                    if (const auto newest =
                            decode_keyframe_request(std::span(wire).first(received.size));
                        newest) {
                        if (!listen_) // Every frame is already a keyframe.
                            continue;
                        // Ignore it while a newer keyframe may still be in flight.
                        if (*newest >= key_frame_ || now_us() - key_sent_us_ >= 250000) {
                            key_wanted_ = true;
                            speed_.lost(now_us());
                        }
                        continue;
                    }
                    if (const auto lost =
                            decode_resend_request(std::span(wire).first(received.size));
                        !lost.empty()) {
                        sent_.answer(socket_, destination_, lost);
                        speed_.lost(now_us());
                        continue;
                    }
                    if (!control_)
                        continue;
                    const auto feedback = decode_feedback(std::span(wire).first(received.size));
                    if (!feedback) {
                        reject();
                        continue;
                    }
                    if (control_->accept(*feedback, now_us())) {
                        if (control_->packet_loss > 0 || control_->frame_loss > 0)
                            speed_.lost(now_us());
                        report();
                    }
                }
            }
            if (Clock::now() >= deadline)
                break;
            std::this_thread::sleep_until(
                std::min(deadline, Clock::now() + std::chrono::milliseconds(5)));
        } while (true);
    }
};
} // namespace cloudy
