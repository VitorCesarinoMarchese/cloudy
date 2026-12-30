#include "render/frame_pipe.hpp"
#include <cstring>
#include <stdexcept>
#include <utility>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif
namespace cloudy {
namespace {
constexpr std::uint32_t magic = 0x4c564944; // LVID
bool write_all(const std::uint8_t *data, std::size_t size) {
    while (size) {
#ifdef _WIN32
        const auto count = _write(1, data, static_cast<unsigned>(size));
#else
        const auto count = write(STDOUT_FILENO, data, size);
        if (count < 0 && errno == EINTR)
            continue;
#endif
        if (count <= 0)
            return false;
        data += count;
        size -= static_cast<std::size_t>(count);
    }
    return true;
}
} // namespace
FramePipe::FramePipe() {
#ifdef _WIN32
    _setmode(1, _O_BINARY);
#elif defined(F_SETPIPE_SZ)
    fcntl(STDOUT_FILENO, F_SETPIPE_SZ, 1024 * 1024); // Fewer switches between programs.
#endif
    writer_ = std::thread([this] { write_frames(); });
}
FramePipe::~FramePipe() {
    {
        const std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    ready_.notify_one();
    writer_.join();
}
void FramePipe::present(const VideoFrame &frame) {
    if (frame.layout != PlaneLayout::i420 || !frame.width || !frame.height || (frame.width & 1) ||
        (frame.height & 1))
        throw std::invalid_argument("frames can only be piped from the software decoder");
    const std::size_t luma = std::size_t(frame.width) * frame.height, size = luma + luma / 2;
    packing_.resize(16 + size);
    auto *out = packing_.data();
    for (const auto value : {magic, frame.width, frame.height, static_cast<std::uint32_t>(size)})
        for (int shift = 24; shift >= 0; shift -= 8)
            *out++ = static_cast<std::uint8_t>(value >> shift);
    for (std::size_t plane = 0; plane < 3; ++plane) {
        const std::size_t width = plane ? frame.width / 2 : frame.width,
                          height = plane ? frame.height / 2 : frame.height;
        for (std::size_t row = 0; row < height; ++row, out += width)
            std::memcpy(out, frame.planes[plane] + static_cast<std::ptrdiff_t>(row) * frame.strides[plane],
                        width);
    }
    {
        const std::lock_guard lock(mutex_);
        superseded_ += !next_.empty();
        std::swap(next_, packing_);
    }
    ready_.notify_one();
}
std::uint64_t FramePipe::superseded() const {
    const std::lock_guard lock(mutex_);
    return superseded_;
}
void FramePipe::write_frames() {
    std::vector<std::uint8_t> writing;
    std::unique_lock lock(mutex_);
    while (true) {
        ready_.wait(lock, [this] { return stopping_ || !next_.empty(); });
        if (next_.empty())
            return;
        std::swap(writing, next_);
        next_.clear();
        lock.unlock();
        const bool written = write_all(writing.data(), writing.size());
        lock.lock();
        if (!written)
            return; // The reader is gone.
    }
}
} // namespace cloudy
