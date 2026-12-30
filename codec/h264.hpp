#pragma once
#include "media/pixels.hpp"
#include "media/video_frame.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>
namespace cloudy {
enum class CodecBackend { software, nvidia, vaapi };
CodecBackend parse_codec_backend(std::string_view name);
inline constexpr std::size_t h264_capacity = 2 * 1024 * 1024;
struct DecodedSize {
    std::uint32_t width, height;
};
// intra: every frame decodes alone. inter: frames reference the previous one,
// which costs far fewer bits, and a keyframe is needed after any loss.
enum class FrameCoding { intra, inter };
class H264Encoder {
  public:
    // An NVIDIA encoder takes either GPU buffers or other pixels, never both.
    H264Encoder(std::uint32_t width, std::uint32_t height, unsigned fps,
                CodecBackend backend = CodecBackend::software, std::uint32_t bitrate = 0,
                FrameCoding coding = FrameCoding::intra, bool gpu_buffers = false);
    ~H264Encoder();
    void set_bitrate(std::uint32_t bitrate);
    std::string_view name() const;
    // Packed RGB24 at exactly the constructor's size.
    std::size_t encode(std::span<const std::byte> rgb, std::span<std::byte> output,
                       bool key = false);
    // 32-bit pixels of any size, scaled to the constructor's size.
    std::size_t encode(const PackedPixels &source, std::span<std::byte> output, bool key = false);
    // Pixels already in GPU memory. Requires VAAPI, or NVIDIA opened with gpu_buffers.
    std::size_t encode(const DmaBufPixels &source, std::span<std::byte> output, bool key = false);
    // Encodes the previous picture again, for recovery while the screen is still.
    std::size_t repeat(std::span<std::byte> output, bool key = false);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
class H264Decoder {
  public:
    explicit H264Decoder(CodecBackend backend = CodecBackend::software);
    ~H264Decoder();
    std::string_view name() const;
    std::optional<VideoFrame> decode(std::span<const std::byte> encoded);
    std::optional<DecodedSize> decode(std::span<const std::byte> encoded, std::span<std::byte> rgb);
    // Converts a frame returned by decode() to packed RGB24.
    void to_rgb(const VideoFrame &frame, std::span<std::byte> rgb);
    // Call when a frame was lost. Dependent frames are refused until a keyframe.
    void lose_reference();
    bool needs_key() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// DRM format modifiers of the 32-bit GPU buffers that this backend can encode directly.
std::vector<std::uint64_t> importable_modifiers(CodecBackend backend);
bool is_dependent_frame(std::span<const std::byte> encoded);
} // namespace cloudy
