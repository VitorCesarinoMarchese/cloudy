#pragma once
#include "codec/sound.hpp"
#include "platform/pipewire.hpp"
#include <array>
#include <cstdint>
#include <spa/param/audio/format-utils.h>
#include <stdexcept>
namespace cloudy {
// Playback of cloudy-client. Capture leaves it out, or two friends would echo each other.
inline constexpr const char *sound_output_name = "cloudy-client";
// Connects a stream in Cloudy's sound format, which PipeWire converts from and to.
inline void connect_sound(pw_stream *stream, pw_direction direction, pw_stream_flags flags) {
    std::array<std::byte, 1024> storage{};
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage.data(), storage.size());
    spa_audio_info_raw format{};
    format.format = SPA_AUDIO_FORMAT_F32;
    format.rate = sound_rate;
    format.channels = sound_channels;
    format.position[0] = SPA_AUDIO_CHANNEL_FL;
    format.position[1] = SPA_AUDIO_CHANNEL_FR;
    const spa_pod *params[]{spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &format)};
    if (pw_stream_connect(stream, direction, PW_ID_ANY, flags, params, 1) < 0)
        throw std::runtime_error("cannot connect a sound stream");
}
} // namespace cloudy
