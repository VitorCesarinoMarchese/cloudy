// Encodes pictures straight from GPU buffers, as screen capture delivers them.
#include "codec/h264.hpp"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
// The extension header needs GLES3's types first.
#include <GLES2/gl2ext.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fcntl.h>
#include <gbm.h>
#include <iostream>
#include <stdexcept>
#include <unistd.h>
#include <vector>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)
namespace {
constexpr std::uint32_t width = 1920, height = 1080;
struct Descriptor {
    int fd;
    ~Descriptor() {
        if (fd >= 0)
            close(fd);
    }
};
struct DeviceDelete {
    void operator()(gbm_device *p) const {
        gbm_device_destroy(p);
    }
};
struct ObjectDelete {
    void operator()(gbm_bo *p) const {
        gbm_bo_destroy(p);
    }
};
// Three color bands, each larger than any chroma or scaling blur.
unsigned channel(std::uint32_t x, unsigned index) {
    constexpr unsigned bands[3][3]{{180, 30, 60}, {10, 160, 230}, {70, 200, 20}};
    return bands[std::min(x / 640, 2U)][index];
}
// Draws with the GPU, as a compositor does. NVIDIA's buffers cannot be mapped for the CPU.
class Painter {
    EGLDisplay display_;
    EGLContext context_ = EGL_NO_CONTEXT;

  public:
    explicit Painter(gbm_device *device)
        : display_(eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, device, nullptr)) {
        CHECK(eglInitialize(display_, nullptr, nullptr) && eglBindAPI(EGL_OPENGL_ES_API));
        const EGLint attributes[]{EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
        context_ = eglCreateContext(display_, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attributes);
        CHECK(context_ != EGL_NO_CONTEXT);
    }
    ~Painter() {
        eglDestroyContext(display_, context_);
        eglTerminate(display_);
    }
    Painter(const Painter &) = delete;
    Painter &operator=(const Painter &) = delete;
    void paint(gbm_bo *buffer) const {
        CHECK(eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, context_));
        const auto create =
            reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
        const auto destroy =
            reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
        const auto attach = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
            eglGetProcAddress("glEGLImageTargetTexture2DOES"));
        CHECK(create && destroy && attach);
        CHECK(gbm_bo_get_plane_count(buffer) == 1);
        const Descriptor shared{gbm_bo_get_fd(buffer)};
        const auto modifier = gbm_bo_get_modifier(buffer);
        const EGLint attributes[]{EGL_WIDTH,
                                  width,
                                  EGL_HEIGHT,
                                  height,
                                  EGL_LINUX_DRM_FOURCC_EXT,
                                  GBM_FORMAT_XRGB8888,
                                  EGL_DMA_BUF_PLANE0_FD_EXT,
                                  shared.fd,
                                  EGL_DMA_BUF_PLANE0_OFFSET_EXT,
                                  static_cast<EGLint>(gbm_bo_get_offset(buffer, 0)),
                                  EGL_DMA_BUF_PLANE0_PITCH_EXT,
                                  static_cast<EGLint>(gbm_bo_get_stride_for_plane(buffer, 0)),
                                  EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
                                  static_cast<EGLint>(modifier & 0xffffffff),
                                  EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
                                  static_cast<EGLint>(modifier >> 32),
                                  EGL_NONE};
        const auto image =
            create(display_, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes);
        if (image == EGL_NO_IMAGE_KHR)
            std::cerr << "EGL error 0x" << std::hex << eglGetError() << " for modifier 0x"
                      << modifier << std::dec << '\n';
        CHECK(image != EGL_NO_IMAGE_KHR);
        GLuint texture = 0, framebuffer = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        attach(GL_TEXTURE_2D, image);
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        glEnable(GL_SCISSOR_TEST);
        const auto level = [](std::uint32_t x, unsigned c) {
            return static_cast<float>(channel(x, c)) / 255.0F;
        };
        for (std::uint32_t x = 0; x < width; x += 640) {
            glScissor(static_cast<GLint>(x), 0, 640, height);
            glClearColor(level(x, 0), level(x, 1), level(x, 2), 1);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        glFinish();
        CHECK(glGetError() == GL_NO_ERROR);
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteTextures(1, &texture);
        destroy(display_, image);
        eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
};
// The source rectangle starts at source_x and fills the picture.
void expect(const std::vector<std::byte> &rgb, std::uint32_t picture_width,
            std::uint32_t picture_height, std::uint32_t source_x, std::uint32_t source_width) {
    for (std::uint32_t band = 0; band < 3; ++band) {
        const auto center = band * 640 + 320;
        if (center < source_x || center >= source_x + source_width)
            continue;
        const auto x = (center - source_x) * picture_width / source_width;
        for (unsigned c = 0; c < 3; ++c) {
            const auto actual = std::to_integer<int>(
                rgb[(std::size_t(picture_height / 2) * picture_width + x) * 3 + c]);
            CHECK(std::abs(actual - static_cast<int>(channel(center, c))) <= 6);
        }
    }
}
// Text-like stripes that scroll, which need many bits at first and few later.
std::uint8_t text(std::uint32_t x, std::uint32_t y) {
    const bool ink = ((x / 3) * 7 + (y / 4) * 13 + ((x / 11) ^ (y / 17))) % 5 == 0;
    return ink && (y / 20) % 2 ? 30 : static_cast<std::uint8_t>(235 - x / 64 % 3 * 20);
}
// Small buffers once made the rate control blur a stream for good.
void stays_sharp(unsigned fps, std::uint32_t bitrate, double least_psnr) {
    using namespace cloudy;
    H264Encoder encoder(width, height, fps, CodecBackend::vaapi, bitrate, FrameCoding::inter);
    H264Decoder decoder;
    std::vector<std::byte> source(std::size_t(width) * height * 4), encoded(h264_capacity),
        rgb(std::size_t(width) * height * 3);
    std::uint32_t offset = 0;
    for (unsigned frame = 0; frame < fps * 2; ++frame) {
        offset = frame % 4 * 8;
        for (std::uint32_t y = 0; y < height; ++y)
            for (std::uint32_t x = 0; x < width; ++x)
                std::fill_n(source.data() + (std::size_t(y) * width + x) * 4, 4,
                            std::byte(text(x + offset, y)));
        const auto bytes = encoder.encode(
            PackedPixels{source, width, height, width * 4, PixelOrder::bgrx}, encoded);
        CHECK(decoder.decode(std::span(encoded).first(bytes), rgb));
    }
    double error = 0;
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            const auto difference =
                std::to_integer<int>(rgb[(std::size_t(y) * width + x) * 3 + 1]) -
                text(x + offset, y);
            error += difference * difference;
        }
    const auto psnr = 10 * std::log10(255.0 * 255 * width * height / error);
    std::cout << fps << " FPS at " << bitrate / 1000 << " kbps: " << psnr << " dB" << std::endl;
    CHECK(psnr >= least_psnr);
}
} // namespace
int main(int argc, char **argv) {
    using namespace cloudy;
    const auto backend = parse_codec_backend(argc > 1 ? argv[1] : "vaapi");
    const Descriptor card{open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC)};
    CHECK(card.fd >= 0);
    const std::unique_ptr<gbm_device, DeviceDelete> device(gbm_create_device(card.fd));
    CHECK(device);
    const Painter painter(device.get());
    const auto modifiers = importable_modifiers(backend);
    CHECK(!modifiers.empty() && importable_modifiers(CodecBackend::software).empty());
    std::vector<std::byte> encoded(h264_capacity);
    for (const auto modifier : modifiers) {
        const std::unique_ptr<gbm_bo, ObjectDelete> buffer(gbm_bo_create_with_modifiers(
            device.get(), width, height, GBM_FORMAT_XRGB8888, &modifier, 1));
        CHECK(buffer);
        painter.paint(buffer.get());
        const Descriptor shared{gbm_bo_get_fd(buffer.get())};
        CHECK(shared.fd >= 0);
        DmaBufPixels pixels{shared.fd,
                            gbm_bo_get_modifier(buffer.get()),
                            {width, height},
                            0,
                            0,
                            width,
                            height,
                            static_cast<std::uint32_t>(gbm_bo_get_plane_count(buffer.get())),
                            {},
                            PixelOrder::bgrx};
        CHECK(pixels.plane_count >= 1 && pixels.plane_count <= 4);
        for (std::uint32_t i = 0; i < pixels.plane_count; ++i)
            pixels.planes[i] = {gbm_bo_get_offset(buffer.get(), static_cast<int>(i)),
                                gbm_bo_get_stride_for_plane(buffer.get(), static_cast<int>(i))};
        for (const auto size : {Dimensions{1920, 1080}, Dimensions{640, 360}}) {
            H264Encoder encoder(size.width, size.height, 30, backend, 4000000, FrameCoding::inter,
                                true);
            H264Decoder decoder;
            std::vector<std::byte> rgb(std::size_t(size.width) * size.height * 3);
            auto bytes = encoder.encode(pixels, encoded);
            CHECK(decoder.decode(std::span(encoded).first(bytes), rgb));
            expect(rgb, size.width, size.height, 0, width);
            // Repeating must not need the capture buffer any more.
            bytes = encoder.repeat(encoded);
            CHECK(is_dependent_frame(std::span(encoded).first(bytes)));
            CHECK(decoder.decode(std::span(encoded).first(bytes), rgb));
            expect(rgb, size.width, size.height, 0, width);
            // A keyframe asked for during a bitrate cut also serves the reopened encoder.
            encoder.set_bitrate(2000000);
            bytes = encoder.encode(pixels, encoded, true);
            CHECK(!is_dependent_frame(std::span(encoded).first(bytes)));
            bytes = encoder.encode(pixels, encoded);
            CHECK(is_dependent_frame(std::span(encoded).first(bytes)));
            auto cropped = pixels;
            cropped.x = 640;
            cropped.width = 1280;
            cropped.height = 720;
            bytes = encoder.encode(cropped, encoded);
            CHECK(decoder.decode(std::span(encoded).first(bytes), rgb));
            expect(rgb, size.width, size.height, 640, 1280);
            cropped.x = 641;
            bool rejected = false;
            try {
                encoder.encode(cropped, encoded);
            } catch (const std::invalid_argument &) {
                rejected = true;
            }
            CHECK(rejected);
            for (int i = 0; i < 200; ++i) // Imports must not accumulate.
                bytes = encoder.encode(pixels, encoded);
        }
        std::cout << "Encoded from a GPU buffer with modifier 0x" << std::hex << modifier
                  << std::dec << ", planes: " << pixels.plane_count << '\n';
    }
    if (backend == CodecBackend::vaapi) { // The limits suit Intel's rate control.
        stays_sharp(60, 8000000, 33);
        stays_sharp(30, 2000000, 26);
    }
}
