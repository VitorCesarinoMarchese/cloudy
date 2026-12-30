#pragma once
#include "common/bitrate.hpp"
#include "protocol/feedback.hpp"
#include <algorithm>
#include <stdexcept>
#include <utility>
namespace cloudy {
class RateControl {
    std::uint64_t session_, sequence_ = 0, last_sequence_ = 0;
    std::array<Probe, 8> probes_{};
    std::optional<Feedback> previous_;
    std::array<std::uint64_t, 3> recent_rtt_{};
    std::array<FeedbackCounters, 4> recent_{}; // About one second.
    std::size_t recent_count_ = 0;
    std::uint64_t next_probe_ = 0, last_feedback_, last_change_, minimum_rtt_ = 0;
    unsigned clean_ = 0;
    std::uint32_t bitrate_;
    void decrease(std::uint64_t now) {
        bitrate_ = std::max(min_bitrate, bitrate_ * 3 / 4);
        last_change_ = now;
        clean_ = 0;
        recent_count_ = 0; // Do not count the same losses twice.
    }
    // At least 10% lost, and too many to be bad luck in a small sample. A frame that
    // vanished whole lost at least one packet, but is not in the packet counters.
    static bool heavy_loss(const FeedbackCounters &now, const FeedbackCounters &before,
                           std::uint64_t least) {
        const auto skipped = now.skipped - before.skipped;
        const auto lost = now.missing - before.missing + skipped;
        return lost >= least && lost * 10 >= now.expected - before.expected + skipped;
    }

  public:
    std::uint64_t reports = 0, rejected = 0, rtt_us = 0;
    double packet_loss = 0, frame_loss = 0, throughput_mbps = 0;
    RateControl(std::uint32_t bitrate, std::uint64_t session, std::uint64_t now)
        : session_(session), last_feedback_(now), last_change_(now), bitrate_(bitrate) {
        if (!session || bitrate < min_bitrate || bitrate > max_bitrate)
            throw std::invalid_argument("adaptive bitrate must be 128 through 8000 kbps");
    }
    std::uint32_t bitrate() const {
        return bitrate_;
    }
    std::uint64_t feedback_age(std::uint64_t now) const {
        return now - last_feedback_;
    }
    std::optional<Probe> probe(std::uint64_t now) {
        if (now < next_probe_)
            return {};
        next_probe_ = now + 250000;
        Probe result{session_, ++sequence_, now};
        probes_[sequence_ % probes_.size()] = result;
        return result;
    }
    bool accept(const Feedback &report, std::uint64_t now) {
        const auto &p = report.probe;
        if (p.session != session_ || p.sequence <= last_sequence_ ||
            p != probes_[p.sequence % probes_.size()] || now < p.sent_us ||
            now - p.sent_us > 1000000) {
            ++rejected;
            return false;
        }
        if (previous_) {
            const auto before = previous_->counters.values(), after = report.counters.values();
            for (std::size_t i = 0; i < before.size(); ++i)
                if (after[i] < before[i]) {
                    ++rejected;
                    return false;
                }
            if (report.received_us <= previous_->received_us ||
                report.counters.missing - previous_->counters.missing >
                    report.counters.expected - previous_->counters.expected ||
                report.counters.corrupt - previous_->counters.corrupt >
                    report.counters.completed - previous_->counters.completed ||
                report.counters.completed - previous_->counters.completed +
                        report.counters.dropped - previous_->counters.dropped >
                    report.counters.expected - previous_->counters.expected) {
                ++rejected;
                return false;
            }
        }
        const auto last_rtt = std::exchange(rtt_us, now - p.sent_us);
        recent_rtt_[reports % recent_rtt_.size()] = rtt_us;
        minimum_rtt_ = reports ? std::min(minimum_rtt_, rtt_us) : rtt_us;
        last_feedback_ = now;
        last_sequence_ = p.sequence;
        ++reports;
        if (previous_) {
            const auto &a = report.counters, &b = previous_->counters;
            const auto expected = a.expected - b.expected, missing = a.missing - b.missing;
            const auto completed = a.completed - b.completed;
            const auto lost = a.dropped - b.dropped + a.skipped - b.skipped;
            packet_loss =
                expected ? 100.0 * static_cast<double>(missing) / static_cast<double>(expected) : 0;
            frame_loss = completed + lost ? 100.0 * static_cast<double>(lost) /
                                                static_cast<double>(completed + lost)
                                          : 0;
            throughput_mbps = static_cast<double>(a.bytes - b.bytes) * 8.0 /
                              static_cast<double>(report.received_us - previous_->received_us);
            // Wi-Fi loses a few packets, and delays some, at any bitrate. One lost packet
            // costs a whole frame, so frame loss says little.
            const auto oldest = std::min(recent_count_, recent_.size());
            const bool lossy =
                heavy_loss(a, b, 8) ||
                (oldest && heavy_loss(a, recent_[(recent_count_ - oldest) % recent_.size()], 5));
            // A queue delays every packet, so even the fastest of the recent replies.
            const bool queued = reports >= recent_rtt_.size() &&
                                *std::ranges::min_element(recent_rtt_) > minimum_rtt_ + 50000;
            // A full link both loses and delays packets. Its queue may be short.
            const auto last_rtts = std::min(rtt_us, last_rtt);
            const bool full = packet_loss >= 2 && last_rtts > minimum_rtt_ + 30000;
            const bool congestion = lossy || full || a.corrupt > b.corrupt || queued;
            const bool uncertain = packet_loss >= 2 || rtt_us > minimum_rtt_ + 50000;
            if (congestion) {
                clean_ = 0;
                if (now - last_change_ >= 500000)
                    decrease(now);
            } else if (uncertain) {
                clean_ = 0;
            } else if (completed && ++clean_ >= 4 && now - last_change_ >= 1000000) {
                bitrate_ = std::min(max_bitrate, bitrate_ + std::max(64000U, bitrate_ / 16));
                last_change_ = now;
                clean_ = 0;
            } else if (!completed)
                clean_ = 0;
        }
        recent_[recent_count_++ % recent_.size()] = report.counters;
        previous_ = report;
        return true;
    }
    void tick(std::uint64_t now) {
        if (now - last_feedback_ >= 1000000 && now - last_change_ >= 1000000)
            decrease(now);
    }
};
} // namespace cloudy
