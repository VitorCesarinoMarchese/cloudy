#pragma once
#include "media/pixels.hpp"
#include <cstdint>
#include <memory>
#include <vector>
struct AVFrame;
struct AVBufferRef;
namespace cloudy {
// Turns packed RGB into NV12 pictures in GPU memory, scaled to one output size.
// Kept apart from h264.cpp so builds without libva only lose this file.
class VaapiConverter {
  public:
    VaapiConverter(std::uint32_t width, std::uint32_t height);
    ~VaapiConverter();
    // FFmpeg frame context that the encoder must share. Owned by the converter.
    AVBufferRef *frames() const;
    // Both replace the picture in output, an allocated AVFrame.
    void convert(const PackedPixels &source, AVFrame *output);
    void convert(const DmaBufPixels &source, AVFrame *output);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
std::vector<std::uint64_t> vaapi_import_modifiers();
} // namespace cloudy
