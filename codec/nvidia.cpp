#include "codec/nvidia.hpp"
extern "C" {
#include <libavutil/hwcontext.h>
}
#define EGL_EGLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
// The extension header needs GLES3's types first.
#include <GLES2/gl2ext.h>
#include <algorithm>
#include <array>
#include <dlfcn.h>
#include <drm_fourcc.h>
#include <stdexcept>
#include <string>
namespace cloudy {
namespace {
void check(int result) {
    if (result < 0) {
        char message[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(result, message, sizeof(message));
        throw std::runtime_error(std::string("FFmpeg CUDA: ") + message);
    }
}
template <class Function> Function egl_function(const char *name) {
    const auto result = reinterpret_cast<Function>(eglGetProcAddress(name));
    if (!result)
        throw std::runtime_error(std::string("EGL lacks ") + name);
    return result;
}
// The few parts of CUDA's stable interface that are needed, so that building Cloudy does not
// need NVIDIA's toolkit. The library comes with the driver.
struct CudaCopy {
    std::size_t from_x = 0, from_y = 0;
    unsigned from_type = 3; // CU_MEMORYTYPE_ARRAY
    const void *from_host = nullptr;
    unsigned long long from_device = 0;
    void *from_array = nullptr;
    std::size_t from_pitch = 0, to_x = 0, to_y = 0;
    unsigned to_type = 2; // CU_MEMORYTYPE_DEVICE
    void *to_host = nullptr;
    unsigned long long to_device = 0;
    void *to_array = nullptr;
    std::size_t to_pitch = 0, width_bytes = 0, height = 0;
};
class Cuda {
    template <class Function> Function load(const char *name) const {
        const auto result = reinterpret_cast<Function>(dlsym(library_, name));
        if (!result)
            throw std::runtime_error(std::string("CUDA lacks ") + name);
        return result;
    }
    // Kept until the program ends, like FFmpeg's own reference to it.
    void *library_ = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
    Cuda() {
        if (!library_)
            throw std::runtime_error("cannot open libcuda.so.1");
        push = load<int (*)(void *)>("cuCtxPushCurrent_v2");
        pop = load<int (*)(void **)>("cuCtxPopCurrent_v2");
        add = load<int (*)(void **, GLuint, GLenum, unsigned)>("cuGraphicsGLRegisterImage");
        remove = load<int (*)(void *)>("cuGraphicsUnregisterResource");
        map = load<int (*)(unsigned, void **, void *)>("cuGraphicsMapResources");
        unmap = load<int (*)(unsigned, void **, void *)>("cuGraphicsUnmapResources");
        array = load<int (*)(void **, void *, unsigned, unsigned)>(
            "cuGraphicsSubResourceGetMappedArray");
        copy = load<int (*)(const CudaCopy *)>("cuMemcpy2D_v2");
    }

  public:
    int (*push)(void *);
    int (*pop)(void **);
    int (*add)(void **, GLuint, GLenum, unsigned);
    int (*remove)(void *);
    int (*map)(unsigned, void **, void *);
    int (*unmap)(unsigned, void **, void *);
    int (*array)(void **, void *, unsigned, unsigned);
    int (*copy)(const CudaCopy *);
    static const Cuda &get() {
        static const Cuda instance;
        return instance;
    }
    static void check(int result, const char *operation) {
        if (result)
            throw std::runtime_error(std::string(operation) + ": CUDA error " +
                                     std::to_string(result));
    }
};
// Makes FFmpeg's CUDA context current for one scope.
class CudaScope {
  public:
    explicit CudaScope(void *context) {
        Cuda::check(Cuda::get().push(context), "cuCtxPushCurrent");
    }
    ~CudaScope() {
        void *old = nullptr;
        Cuda::get().pop(&old);
    }
    CudaScope(const CudaScope &) = delete;
    CudaScope &operator=(const CudaScope &) = delete;
};
void *cuda_context(AVBufferRef *device) {
    // AVCUDADeviceContext starts with the context. Its header needs NVIDIA's toolkit.
    const auto *base = reinterpret_cast<AVHWDeviceContext *>(device->data);
    return *static_cast<void **>(base->hwctx);
}
// The display of the GPU that CUDA calls device 0, which FFmpeg opens. Shared by all
// converters and kept until the program ends, because closing it would affect them all.
EGLDisplay display() {
    static const EGLDisplay result = [] {
        std::array<EGLDeviceEXT, 16> devices{};
        EGLint count = 0;
        if (!egl_function<PFNEGLQUERYDEVICESEXTPROC>("eglQueryDevicesEXT")(
                static_cast<EGLint>(devices.size()), devices.data(), &count))
            throw std::runtime_error("cannot list EGL devices");
        const auto attribute =
            egl_function<PFNEGLQUERYDEVICEATTRIBEXTPROC>("eglQueryDeviceAttribEXT");
        for (const auto device : std::span(devices).first(static_cast<std::size_t>(count))) {
            EGLAttrib number = -1;
            if (!attribute(device, EGL_CUDA_DEVICE_NV, &number) || number != 0)
                continue;
            const auto found = eglGetPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, device, nullptr);
            if (found != EGL_NO_DISPLAY && eglInitialize(found, nullptr, nullptr))
                return found;
        }
        throw std::runtime_error("no EGL display for the NVIDIA GPU");
    }();
    return result;
}
constexpr const char *vertex_source = R"(#version 300 es
uniform vec4 region; // The visible part of the buffer: x, y, width, height.
out vec2 at;
void main() {
    vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);
    at = region.xy + corner * region.zw;
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
})";
// Writes blue first, the order that NVENC reads.
constexpr const char *fragment_source = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float;
uniform samplerExternalOES picture;
in vec2 at;
out vec4 color;
void main() {
    color = vec4(texture(picture, at).bgr, 1.0);
})";
void compile(GLuint program, GLenum kind, const char *source) {
    const auto shader = glCreateShader(kind);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint done = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &done);
    if (done)
        glAttachShader(program, shader);
    glDeleteShader(shader); // Freed together with the program.
    if (!done)
        throw std::runtime_error("cannot compile the capture shader");
}
} // namespace
struct NvidiaConverter::Impl {
    const Cuda &cuda = Cuda::get();
    void *context;
    AVBufferRef *target = nullptr;
    EGLDisplay egl = display();
    EGLContext gl = EGL_NO_CONTEXT;
    GLsizei width, height;
    GLuint program = 0, texture = 0, framebuffer = 0, vertices = 0, source = 0;
    GLint region = -1;
    void *shared = nullptr; // The texture, as CUDA knows it.
    PFNEGLCREATEIMAGEKHRPROC create_image =
        egl_function<PFNEGLCREATEIMAGEKHRPROC>("eglCreateImageKHR");
    PFNEGLDESTROYIMAGEKHRPROC destroy_image =
        egl_function<PFNEGLDESTROYIMAGEKHRPROC>("eglDestroyImageKHR");
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC attach_image =
        egl_function<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>("glEGLImageTargetTexture2DOES");

    Impl(AVBufferRef *device, std::uint32_t w, std::uint32_t h)
        : context(cuda_context(device)), width(static_cast<GLsizei>(w)),
          height(static_cast<GLsizei>(h)) {
        try {
            open(device);
        } catch (...) {
            close();
            throw;
        }
    }
    ~Impl() {
        close();
    }
    Impl(const Impl &) = delete;
    Impl &operator=(const Impl &) = delete;
    void make_current() const {
        if (!eglMakeCurrent(egl, EGL_NO_SURFACE, EGL_NO_SURFACE, gl))
            throw std::runtime_error("cannot use the EGL context");
    }
    void open(AVBufferRef *device) {
        target = av_hwframe_ctx_alloc(device);
        if (!target)
            throw std::bad_alloc();
        auto *frames = reinterpret_cast<AVHWFramesContext *>(target->data);
        frames->format = AV_PIX_FMT_CUDA;
        frames->sw_format = AV_PIX_FMT_BGR0;
        frames->width = width;
        frames->height = height;
        check(av_hwframe_ctx_init(target));

        const EGLint attributes[]{EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE};
        if (!eglBindAPI(EGL_OPENGL_ES_API) ||
            (gl = eglCreateContext(egl, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attributes)) ==
                EGL_NO_CONTEXT)
            throw std::runtime_error("cannot create an EGL context");
        make_current();
        program = glCreateProgram();
        compile(program, GL_VERTEX_SHADER, vertex_source);
        compile(program, GL_FRAGMENT_SHADER, fragment_source);
        glLinkProgram(program);
        GLint linked = 0;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked)
            throw std::runtime_error("cannot link the capture shader");
        region = glGetUniformLocation(program, "region");
        glGenVertexArrays(1, &vertices);
        glGenTextures(1, &source);
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            throw std::runtime_error("cannot draw into the shared texture");
        const CudaScope scope(context);
        constexpr unsigned read_only = 1;
        Cuda::check(cuda.add(&shared, texture, GL_TEXTURE_2D, read_only),
                    "cuGraphicsGLRegisterImage");
    }
    void close() {
        if (gl != EGL_NO_CONTEXT && eglMakeCurrent(egl, EGL_NO_SURFACE, EGL_NO_SURFACE, gl)) {
            if (shared) {
                const CudaScope scope(context);
                cuda.remove(shared);
            }
            glDeleteFramebuffers(1, &framebuffer);
            glDeleteTextures(1, &texture);
            glDeleteTextures(1, &source);
            glDeleteVertexArrays(1, &vertices);
            glDeleteProgram(program);
            eglMakeCurrent(egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (gl != EGL_NO_CONTEXT)
            eglDestroyContext(egl, gl);
        av_buffer_unref(&target);
    }
    EGLImageKHR import(const DmaBufPixels &pixels) const {
        std::array<EGLint, 6 + 4 * 10 + 1> attributes{};
        std::size_t count = 0;
        const auto set = [&](EGLint name, std::uint32_t value) {
            attributes[count++] = name;
            attributes[count++] = static_cast<EGLint>(value);
        };
        set(EGL_WIDTH, pixels.buffer.width);
        set(EGL_HEIGHT, pixels.buffer.height);
        set(EGL_LINUX_DRM_FOURCC_EXT,
            pixels.order == PixelOrder::bgrx ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_XBGR8888);
        constexpr EGLint names[4][5]{
            {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE0_PITCH_EXT,
             EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT},
            {EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT,
             EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT},
            {EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE2_PITCH_EXT,
             EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT},
            {EGL_DMA_BUF_PLANE3_FD_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT,
             EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT},
        };
        for (std::uint32_t i = 0; i < pixels.plane_count; ++i) {
            set(names[i][0], static_cast<std::uint32_t>(pixels.fd));
            set(names[i][1], pixels.planes[i].offset);
            set(names[i][2], pixels.planes[i].stride);
            set(names[i][3], static_cast<std::uint32_t>(pixels.modifier));
            set(names[i][4], static_cast<std::uint32_t>(pixels.modifier >> 32));
        }
        attributes[count] = EGL_NONE;
        const auto image =
            create_image(egl, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes.data());
        if (image == EGL_NO_IMAGE_KHR)
            throw std::runtime_error("EGL cannot import the captured buffer");
        return image;
    }
    void draw(const DmaBufPixels &pixels) const {
        struct Image {
            const Impl &owner;
            EGLImageKHR handle;
            ~Image() {
                owner.destroy_image(owner.egl, handle);
            }
        } const image{*this, import(pixels)};
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, source);
        attach_image(GL_TEXTURE_EXTERNAL_OES, image.handle);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glUseProgram(program);
        const auto w = static_cast<float>(pixels.buffer.width),
                   h = static_cast<float>(pixels.buffer.height);
        glUniform4f(region, static_cast<float>(pixels.x) / w, static_cast<float>(pixels.y) / h,
                    static_cast<float>(pixels.width) / w, static_cast<float>(pixels.height) / h);
        glBindVertexArray(vertices);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glViewport(0, 0, width, height);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (glGetError() != GL_NO_ERROR)
            throw std::runtime_error("cannot draw the captured buffer");
    }
    void copy(const AVFrame &output) {
        const CudaScope scope(context);
        // Mapping waits, on the GPU, for the drawing above.
        Cuda::check(cuda.map(1, &shared, nullptr), "cuGraphicsMapResources");
        void *array = nullptr;
        auto result = cuda.array(&array, shared, 0, 0);
        if (!result) {
            CudaCopy work;
            work.from_array = array;
            work.to_device = reinterpret_cast<std::uintptr_t>(output.data[0]);
            work.to_pitch = static_cast<std::size_t>(output.linesize[0]);
            work.width_bytes = static_cast<std::size_t>(width) * 4;
            work.height = static_cast<std::size_t>(height);
            // Returns when the copy is done, so nothing reads the source any more.
            result = cuda.copy(&work);
        }
        const auto unmapped = cuda.unmap(1, &shared, nullptr);
        Cuda::check(result, "copying the captured picture");
        Cuda::check(unmapped, "cuGraphicsUnmapResources");
    }
};
NvidiaConverter::NvidiaConverter(AVBufferRef *device, std::uint32_t width, std::uint32_t height)
    : impl_(std::make_unique<Impl>(device, width, height)) {}
NvidiaConverter::~NvidiaConverter() = default;
AVBufferRef *NvidiaConverter::frames() const {
    return impl_->target;
}
void NvidiaConverter::convert(const DmaBufPixels &pixels, AVFrame *output) {
    auto &s = *impl_;
    if (!valid_pixels(pixels))
        throw std::invalid_argument("invalid NVIDIA DMA-BUF");
    s.make_current();
    s.draw(pixels);
    av_frame_unref(output);
    check(av_hwframe_get_buffer(s.target, output, 0));
    output->color_range = AVCOL_RANGE_MPEG;
    output->colorspace = AVCOL_SPC_BT470BG;
    s.copy(*output);
}
std::vector<std::uint64_t> nvidia_import_modifiers(AVBufferRef *device) try {
    const NvidiaConverter converter(device, 64, 64); // Fails here if the GPU cannot do it.
    const auto query =
        egl_function<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>("eglQueryDmaBufModifiersEXT");
    const auto list = [&](std::uint32_t format) {
        EGLint count = 0;
        const auto fourcc = static_cast<EGLint>(format);
        if (!query(display(), fourcc, 0, nullptr, nullptr, &count) || count <= 0)
            return std::vector<std::uint64_t>{};
        std::vector<EGLuint64KHR> found(static_cast<std::size_t>(count));
        query(display(), fourcc, count, found.data(), nullptr, &count);
        return std::vector<std::uint64_t>(found.begin(), found.begin() + count);
    };
    auto result = list(DRM_FORMAT_XRGB8888);
    const auto other = list(DRM_FORMAT_XBGR8888);
    std::erase_if(result, [&](std::uint64_t modifier) {
        // Another GPU could draw the desktop, and only linear buffers would match. This GPU
        // may not reach those, so leave them to shared memory.
        return modifier == DRM_FORMAT_MOD_LINEAR ||
               std::ranges::find(other, modifier) == other.end();
    });
    result.resize(std::min(result.size(), std::size_t(64)));
    return result;
} catch (const std::runtime_error &) {
    return {};
}
} // namespace cloudy
