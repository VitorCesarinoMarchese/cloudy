#include "codec/h264.hpp"
#include "codec/options.hpp"
#include "common/parent.hpp"
#include "common/runtime.hpp"
#include "media/raw_frame.hpp"
#include "platform/timer.hpp"
#include "platform/udp.hpp"
#include "protocol/feedback.hpp"
#include "protocol/viewer_name.hpp"
#include "transport/reassembly.hpp"
#include "transport/resend_buffer.hpp"
#include "transport/session.hpp"
#include "render/frame_pipe.hpp"
#ifdef CLOUDY_SOUND
#include "client/sound_player.hpp"
#endif
#ifdef CLOUDY_RENDER
#include "render/window.hpp"
#endif
#include <array>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <utility>
#include <vector>
namespace {
// The name comes in a file, because Windows changes other alphabets in arguments.
std::string take_name(int &argc, char **argv) {
    int write = 1;
    std::string name;
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) != "--name-file") {
            argv[write++] = argv[i];
            continue;
        }
        if (++i == argc || !name.empty())
            throw std::invalid_argument("--name-file needs one path");
        std::ifstream file(argv[i], std::ios::binary);
        std::getline(file, name);
        if (!cloudy::is_viewer_name(name))
            throw std::invalid_argument("--name-file needs one line of text, at most 128 bytes");
    }
    argc = write;
    argv[argc] = nullptr;
    return name;
}
} // namespace
int main(int argc, char **argv) {
    try {
        cloudy::take_stop_on_eof(argc, argv);
        const cloudy::TimerResolution timer_resolution;
        const auto network = cloudy::take_network_options(argc, argv, cloudy::SessionRole::receiver);
        const auto name = take_name(argc, argv);
        const bool with_sound = cloudy::take_flag(argc, argv, "--sound");
        const std::string_view mode = argc > 1 ? argv[1] : "";
        const bool pipe_mode = mode == "--pipe-h264";
        const bool window_mode = mode == "--view-h264" || mode == "--view-raw";
        const bool view_mode = window_mode || pipe_mode;
        const bool h264_mode = mode == "--h264" || mode == "--view-h264" || pipe_mode;
        const auto backend =
            h264_mode ? cloudy::take_codec_option(argc, argv) : cloudy::CodecBackend::software;
        const bool raw_mode = h264_mode || mode == "--raw" || mode == "--view-raw";
        const int required = raw_mode ? (view_mode ? 5 : 6) : 4;
        if (argc != required && argc != required + 1) {
            std::cerr << "Usage: cloudy-client BIND_IPv4 PORT SECONDS [FRAME_TIMEOUT_MS]\n"
                         "       cloudy-client --raw|--h264 BIND_IPv4 PORT SECONDS OUTPUT.ppm "
                         "[FRAME_TIMEOUT_MS] [--codec software|nvidia|vaapi]\n"
                         "       cloudy-client --view-raw|--view-h264|--pipe-h264 BIND_IPv4 PORT SECONDS "
                         "[FRAME_TIMEOUT_MS] [--codec software|nvidia|vaapi]\n"
                         "       Secure modes also require --key-file PATH --peer IPv4\n"
                         "       With --connect instead of --peer, the address is the host's\n"
                         "       --name-file PATH tells the host what to call this viewer\n"
                         "       --sound plays the sound that comes with H.264 video\n";
            return 1;
        }
        using namespace cloudy;
        const int offset = raw_mode ? 1 : 0;
        const auto local = Endpoint::parse(
            argv[1 + offset], static_cast<std::uint16_t>(number(argv[2 + offset], 0, 65535)));
        const auto seconds = number(argv[3 + offset], 1, 86400);
        const auto timeout_ms = argc == required + 1 ? number(argv[required], 1, 1000) : 100;
        std::unique_ptr<FramePipe> pipe;
        if (pipe_mode) {
            if (backend != CodecBackend::software)
                throw std::invalid_argument("--pipe-h264 needs --codec software");
            std::cout.rdbuf(std::cerr.rdbuf()); // Standard output carries only pictures.
            pipe = std::make_unique<FramePipe>();
        }
#ifdef CLOUDY_RENDER
        auto window = window_mode ? std::make_unique<VideoWindow>() : nullptr;
        std::uint64_t window_time = 0;
#else
        if (window_mode)
            throw std::runtime_error("live preview requires a build with CLOUDY_RENDER=ON");
#endif
        if (with_sound && !h264_mode)
            throw std::invalid_argument("--sound needs H.264 video");
#ifdef CLOUDY_SOUND
        std::unique_ptr<SoundPlayer> sound;
        if (with_sound)
            try {
                sound = std::make_unique<SoundPlayer>();
            } catch (const std::exception &error) { // The video is still worth watching.
                std::cout << "Sound: unavailable, " << error.what() << '\n' << std::flush;
            }
#else
        if (with_sound)
            throw std::runtime_error("sound was disabled at build time");
#endif
        SessionSocket socket(network.local(local, SessionRole::receiver), SessionRole::receiver, network);
        if (network.viewer_connects)
            socket.connect(local);
        std::uint64_t generation = 0;
        Reassembler reassembly{std::chrono::milliseconds(timeout_ms)};
        // Long enough for two round trips over Wi-Fi, unless a time was given.
        ResendBuffer resends{reassembly.stats,
                             std::chrono::milliseconds(argc == required + 1 ? timeout_ms : 250)};
        auto decoder = h264_mode ? std::make_unique<H264Decoder>(backend) : nullptr;
        std::vector<std::byte> snapshot;
        std::uint64_t last_frame = 0, lost_frames = 0, waiting = 0, key_requests = 0,
                      key_request_time = 0;
        bool dependent_stream = false;
        std::uint64_t decode_us = 0, decode_attempts = 0;
        std::uint64_t presented = 0, present_us = 0, present_max_us = 0;
        std::uint64_t shown_at = 0, longest_gap_us = 0; // Since the last report.
        std::optional<Endpoint> peer;
        std::array<std::byte, datagram_size> wire{};
        std::uint64_t packets = 0, bytes = 0, valid = 0, corrupt = 0, foreign = 0;
        std::uint64_t previous_valid = 0, previous_bytes = 0;
        std::uint64_t feedback_time = 0, name_time = 0;
        // Call before decoding: a keyframe completed by the same packet still counts.
        auto note_losses = [&] {
            const auto lost = reassembly.stats.dropped + reassembly.stats.skipped;
            if (decoder && lost != lost_frames)
                decoder->lose_reference();
            lost_frames = lost;
        };
        const auto start = now_us();
        auto report_time = start;
        auto report = [&](std::uint64_t now) {
            const double elapsed = static_cast<double>(now - report_time) / 1000000.0;
            const auto &s = reassembly.stats;
            std::cout << std::fixed << std::setprecision(2)
                      << "FPS: " << static_cast<double>(valid - previous_valid) / elapsed
                      << " Packets: " << packets;
            auto percentage = [](const char *label, std::optional<double> value) {
                std::cout << label;
                if (value)
                    std::cout << *value << '%';
                else
                    std::cout << "N/A";
            };
            percentage(" Observed packet loss: ", s.packet_loss_percent());
            percentage(" Frame loss: ", s.frame_loss_percent());
            std::cout << " Dropped: " << s.dropped << " frames Missing: " << s.missing
                      << " Expired: " << s.expired << " Superseded: " << s.superseded
                      << " Shutdown: " << s.shutdown << " Skipped: " << s.skipped
                      << " RTT: N/A Throughput: "
                      << static_cast<double>(bytes - previous_bytes) * 8.0 / elapsed / 1000000.0
                      << " Mbps Validated: " << valid << " Corrupt: " << corrupt
                      << " Invalid: " << s.invalid << " Duplicates: " << s.duplicates
                      << " Stale: " << s.stale << " Foreign: " << foreign
                      << " Decode mean us: " << (decode_attempts ? decode_us / decode_attempts : 0);
            if (dependent_stream || key_requests)
                std::cout << " Waiting: " << waiting << " Keyframe requests: " << key_requests
                          << " Recovered: " << resends.recovered;
            if (view_mode)
                std::cout << " Presented: " << presented
                          << " Present mean us: " << (presented ? present_us / presented : 0)
                          << " Present max us: " << present_max_us
                          << " Longest gap ms: " << std::exchange(longest_gap_us, 0) / 1000;
            if (pipe)
                std::cout << " Superseded pictures: " << pipe->superseded();
            if (socket.secured())
                std::cout << " Sessions: " << socket.generation()
                          << " Security rejected: " << socket.rejected()
                          << " Unsent: " << socket.unsent();
#ifdef CLOUDY_SOUND
            if (sound)
                sound->report(std::cout);
#endif
            std::cout << " \n" << std::flush;
            report_time = now;
            previous_valid = valid;
            previous_bytes = bytes;
        };
        // Takes packets in order and shows the frame that one completes.
        auto handle = [&](std::span<const std::byte> packet) {
            const auto now = now_us();
            const auto header = decode(packet);
            const auto frame = reassembly.accept(packet, now);
            note_losses();
            if (frame) {
                bool correct = true, skipped = false;
                if (raw_mode) {
                    std::optional<RawFrameView> raw;
                    std::optional<VideoFrame> video;
                    if (h264_mode) {
                        const bool dependent = is_dependent_frame(*frame);
                        dependent_stream |= dependent;
                        if (dependent && header->frame_id != last_frame + 1)
                            decoder->lose_reference();
                        last_frame = header->frame_id;
                        // Undecodable until a keyframe arrives, but not corrupt.
                        skipped = dependent && decoder->needs_key();
                        if (!skipped) {
                            const auto before = now_us();
                            video = decoder->decode(*frame);
                            decode_us += now_us() - before;
                            ++decode_attempts;
                        }
                        if (video && !view_mode && valid == 0) {
                            snapshot.resize(std::size_t(video->width) * video->height * 3);
                            decoder->to_rgb(*video, snapshot);
                            raw = RawFrameView{video->width, video->height, snapshot};
                        }
                    } else
                        raw = read_raw_frame(*frame);
                    correct = raw.has_value() || video.has_value();
                    if (raw && !view_mode && valid == 0) {
                        std::ofstream image(argv[5], std::ios::binary | std::ios::trunc);
                        image << "P6\n" << raw->width << ' ' << raw->height << "\n255\n";
                        image.write(reinterpret_cast<const char *>(raw->pixels.data()),
                                    static_cast<std::streamsize>(raw->pixels.size()));
                        image.close();
                        if (!image)
                            throw std::runtime_error("cannot write capture snapshot");
                        std::cout << "Snapshot: " << raw->width << 'x' << raw->height << '\n';
                    }
                    if (pipe && video) {
                        pipe->present(*video);
                        ++presented;
                    }
#ifdef CLOUDY_RENDER
                    if (window && (raw || video)) {
                        const auto before = now_us();
                        if (video)
                            window->present(*video);
                        else
                            window->present(*raw);
                        const auto elapsed = now_us() - before;
                        present_us += elapsed;
                        present_max_us = std::max(present_max_us, elapsed);
                        ++presented;
                    }
#endif
                } else {
                    for (std::size_t i = 0; i < frame->size(); ++i)
                        if ((*frame)[i] != synthetic_byte(header->frame_id, i)) {
                            correct = false;
                            break;
                        }
                }
                if (skipped)
                    ++waiting;
                else if (correct) {
                    ++valid;
                    const auto shown = now_us();
                    if (shown_at)
                        longest_gap_us = std::max(longest_gap_us, shown - shown_at);
                    shown_at = shown;
                } else
                    ++corrupt;
            }
        };
        const auto is_key = [](std::span<const std::byte> start_of_frame) {
            return !is_dependent_frame(start_of_frame);
        };
        std::cout << "Listening: " << socket.local_endpoint().port << std::endl;
        if (decoder)
            std::cout << "Decoder: " << decoder->name() << '\n' << std::flush;
#ifdef CLOUDY_RENDER
        if (window)
            std::cout << "Display: SDL3 " << window->renderer() << '\n' << std::flush;
#endif
        while (now_us() - start < std::uint64_t(seconds) * 1000000) {
#ifdef CLOUDY_RENDER
            // Not once per packet: a 1080p stream brings hundreds of packets a second.
            if (window && now_us() - window_time >= 8000) {
                window_time = now_us();
                if (!window->poll())
                    break;
            }
#endif
#ifdef CLOUDY_SOUND
            if (sound)
                for (const auto &line : ParentLines::instance().take())
                    sound->obey(line);
#endif
            const auto received = socket.receive(wire, static_cast<int>(std::min(timeout_ms, 10U)));
            if (socket.generation() != generation) {
                if (generation && decoder)
                    decoder = std::make_unique<H264Decoder>(backend);
                generation = socket.generation();
#ifdef CLOUDY_SOUND
                if (sound)
                    sound->restart();
#endif
                reassembly.reset_session();
                resends.reset();
                peer.reset();
                feedback_time = name_time = 0;
                last_frame = 0;
            }
            const auto now = now_us();
            reassembly.expire(now);
            note_losses();
            bool control_packet = false;
            if (received.status == ReceiveStatus::packet &&
                is_feedback(std::span(wire).first(received.size))) {
                control_packet = true;
#ifdef CLOUDY_SOUND
                if (sound && peer && received.peer == *peer)
                    if (const auto packet = decode_sound(std::span(wire).first(received.size)))
                        sound->accept(*packet);
#endif
                const auto probe = decode_probe(std::span(wire).first(received.size));
                if (h264_mode && peer && received.peer == *peer && probe &&
                    now - feedback_time >= 100000) {
                    const auto &s = reassembly.stats;
                    socket.send(*peer, encode_feedback(
                                           {*probe,
                                            now,
                                            {s.expected, s.missing + resends.recovered, s.completed,
                                             s.dropped, s.skipped, corrupt, bytes}}));
                    feedback_time = now;
                }
            }
            if (!control_packet && received.status != ReceiveStatus::timeout) {
                if (peer && received.peer != *peer)
                    ++foreign;
                else {
                    ++packets;
                    bytes += received.size;
                    if (received.status == ReceiveStatus::truncated)
                        ++reassembly.stats.invalid;
                    else {
                        const auto packet = std::span(wire).first(received.size);
                        const auto header = decode(packet);
                        if (header && !peer)
                            peer = received.peer;
                        // A lone frame needs no others, so a loss is not worth waiting for.
                        if (dependent_stream)
                            resends.accept(packet, now, is_key, handle);
                        else {
                            handle(packet);
                            if (dependent_stream && header)
                                resends.start(header->frame_id + 1);
                        }
                    }
                }
            }
            if (dependent_stream && peer) {
                resends.release(now, handle);
                if (const auto lost = resends.missing(now); !lost.empty())
                    socket.send(*peer, encode_resend_request(lost));
            }
            // Before the first loss a missing keyframe is simply still on its way.
            if (decoder && decoder->needs_key() && peer &&
                (dependent_stream || lost_frames || corrupt) && now - key_request_time >= 100000) {
                socket.send(*peer, encode_keyframe_request(reassembly.newest_finished()));
                key_request_time = now;
                ++key_requests;
            }
            // Repeated, because it can get lost.
            if (!name.empty() && peer && now - name_time >= 2000000) {
                socket.send(*peer, encode_viewer_name(name));
                name_time = now;
            }
            if (now - report_time >= 1000000)
                report(now);
        }
        reassembly.finish();
        report(now_us());
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
