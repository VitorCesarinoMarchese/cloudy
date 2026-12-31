#pragma once
#include <cstddef>
#include <memory>
#include <span>
#include <vector>
struct OpusEncoder;
struct OpusDecoder;
namespace cloudy {
// Sound is stereo, with interleaved samples from -1 to 1. A block is the 10 ms in one packet.
inline constexpr unsigned sound_rate = 48000, sound_channels = 2;
inline constexpr std::size_t sound_block = sound_rate / 100 * sound_channels;
class SoundEncoder {
    struct Delete {
        void operator()(OpusEncoder *encoder) const;
    };
    std::unique_ptr<OpusEncoder, Delete> encoder_;

  public:
    SoundEncoder();
    std::vector<std::byte> encode(std::span<const float, sound_block> samples);
};
class SoundDecoder {
    struct Delete {
        void operator()(OpusDecoder *decoder) const;
    };
    std::unique_ptr<OpusDecoder, Delete> decoder_;

  public:
    SoundDecoder();
    // False if data is not one block of sound.
    bool decode(std::span<const std::byte> data, std::span<float, sound_block> samples);
    // Makes up a block in place of a lost one.
    void conceal(std::span<float, sound_block> samples);
    void reset();
};
} // namespace cloudy
