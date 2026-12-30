#pragma once
#include "media/pixels.hpp"
#include <cstdint>
#include <memory>
#include <vector>
struct AVFrame;
struct AVBufferRef;
namespace cloudy {
// Copies captured GPU buffers into pictures that NVENC reads, scaled to one output size.
// Pixels never pass through the CPU's memory. CUDA cannot import a compositor's buffer
// itself, so OpenGL draws it into a texture that both can use.
class NvidiaConverter {
  public:
    // device is FFmpeg's CUDA device.
    NvidiaConverter(AVBufferRef *device, std::uint32_t width, std::uint32_t height);
    ~NvidiaConverter();
    // FFmpeg frame context that the encoder must share. Owned by the converter.
    AVBufferRef *frames() const;
    // Replaces the picture in output, an allocated AVFrame. The source is free afterwards.
    void convert(const DmaBufPixels &source, AVFrame *output);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
// Empty if this GPU cannot import buffers, so capture falls back to shared memory.
std::vector<std::uint64_t> nvidia_import_modifiers(AVBufferRef *device);
} // namespace cloudy
