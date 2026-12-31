#include "codec/sound.hpp"
#include "protocol/sound.hpp"
#include <algorithm>
#include <opus.h>
#include <stdexcept>
namespace cloudy {
namespace {
constexpr int block_frames = static_cast<int>(sound_block / sound_channels);
constexpr int bits_per_second = 128000;
} // namespace
void SoundEncoder::Delete::operator()(OpusEncoder *encoder) const {
    opus_encoder_destroy(encoder);
}
void SoundDecoder::Delete::operator()(OpusDecoder *decoder) const {
    opus_decoder_destroy(decoder);
}
SoundEncoder::SoundEncoder() {
    int error = OPUS_OK;
    // Without the speech modes, which add delay and suit neither games nor music.
    encoder_.reset(opus_encoder_create(sound_rate, sound_channels,
                                       OPUS_APPLICATION_RESTRICTED_LOWDELAY, &error));
    if (error != OPUS_OK ||
        opus_encoder_ctl(encoder_.get(), OPUS_SET_BITRATE(bits_per_second)) != OPUS_OK)
        throw std::runtime_error("cannot create Opus encoder");
}
std::vector<std::byte> SoundEncoder::encode(std::span<const float, sound_block> samples) {
    std::vector<std::byte> data(max_sound_block);
    const auto size = opus_encode_float(encoder_.get(), samples.data(), block_frames,
                                        reinterpret_cast<unsigned char *>(data.data()),
                                        static_cast<opus_int32>(data.size()));
    if (size < 1)
        throw std::runtime_error("cannot encode sound");
    data.resize(static_cast<std::size_t>(size));
    return data;
}
SoundDecoder::SoundDecoder() {
    int error = OPUS_OK;
    decoder_.reset(opus_decoder_create(sound_rate, sound_channels, &error));
    if (error != OPUS_OK)
        throw std::runtime_error("cannot create Opus decoder");
}
bool SoundDecoder::decode(std::span<const std::byte> data, std::span<float, sound_block> samples) {
    const auto *bytes = reinterpret_cast<const unsigned char *>(data.data());
    const auto size = static_cast<opus_int32>(data.size());
    return opus_decoder_get_nb_samples(decoder_.get(), bytes, size) == block_frames &&
           opus_decode_float(decoder_.get(), bytes, size, samples.data(), block_frames, 0) ==
               block_frames;
}
void SoundDecoder::conceal(std::span<float, sound_block> samples) {
    if (opus_decode_float(decoder_.get(), nullptr, 0, samples.data(), block_frames, 0) !=
        block_frames)
        std::ranges::fill(samples, 0.0F);
}
void SoundDecoder::reset() {
    opus_decoder_ctl(decoder_.get(), OPUS_RESET_STATE);
}
} // namespace cloudy
