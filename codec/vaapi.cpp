#include "codec/vaapi.hpp"
extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
}
#include <drm_fourcc.h>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drmcommon.h>
#include <va/va_vpp.h>
namespace cloudy {
namespace {
void check(int result) {
    if (result < 0) {
        char message[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(result, message, sizeof(message));
        throw std::runtime_error(std::string("FFmpeg VAAPI: ") + message);
    }
}
void check_va(VAStatus status, const char *operation) {
    if (status != VA_STATUS_SUCCESS)
        throw std::runtime_error(std::string(operation) + ": " + vaErrorStr(status));
}
struct BufferDelete {
    void operator()(AVBufferRef *p) const {
        av_buffer_unref(&p);
    }
};
struct FrameDelete {
    void operator()(AVFrame *p) const {
        av_frame_free(&p);
    }
};
using Buffer = std::unique_ptr<AVBufferRef, BufferDelete>;
using Frame = std::unique_ptr<AVFrame, FrameDelete>;
VASurfaceID surface(const AVFrame &frame) {
    return static_cast<VASurfaceID>(reinterpret_cast<std::uintptr_t>(frame.data[3]));
}
} // namespace
struct VaapiConverter::Impl {
    int width, height;
    Buffer device, target, source;
    PixelOrder source_order = PixelOrder::bgrx;
    Dimensions source_size{};
    Frame uploaded{av_frame_alloc()}, borrowed{av_frame_alloc()};
    VADisplay display = nullptr;
    VAConfigID config = VA_INVALID_ID;
    VAContextID context = VA_INVALID_ID;
    Impl(std::uint32_t w, std::uint32_t h)
        : width(static_cast<int>(w)), height(static_cast<int>(h)) {
        if (!uploaded || !borrowed)
            throw std::bad_alloc();
        AVBufferRef *created = nullptr;
        check(av_hwdevice_ctx_create(&created, AV_HWDEVICE_TYPE_VAAPI, nullptr, nullptr, 0));
        device.reset(created);
        const auto *base = reinterpret_cast<AVHWDeviceContext *>(device->data);
        display = static_cast<AVVAAPIDeviceContext *>(base->hwctx)->display;
        target = pool(AV_PIX_FMT_NV12, width, height, 4);
        VAConfigAttrib format{VAConfigAttribRTFormat, VA_RT_FORMAT_YUV420};
        check_va(vaCreateConfig(display, VAProfileNone, VAEntrypointVideoProc, &format, 1, &config),
                 "VAAPI video processing is unavailable");
        const auto status =
            vaCreateContext(display, config, width, height, VA_PROGRESSIVE, nullptr, 0, &context);
        if (status != VA_STATUS_SUCCESS)
            vaDestroyConfig(display, config);
        check_va(status, "vaCreateContext");
    }
    ~Impl() {
        vaDestroyContext(display, context);
        vaDestroyConfig(display, config);
    }
    Buffer pool(AVPixelFormat format, int w, int h, int size) const {
        Buffer result(av_hwframe_ctx_alloc(device.get()));
        if (!result)
            throw std::bad_alloc();
        auto *frames = reinterpret_cast<AVHWFramesContext *>(result->data);
        frames->format = AV_PIX_FMT_VAAPI;
        frames->sw_format = format;
        frames->width = w;
        frames->height = h;
        frames->initial_pool_size = size;
        check(av_hwframe_ctx_init(result.get()));
        return result;
    }
    // The GPU converts and scales in one pass.
    void process(VASurfaceID from, const VARectangle &region, AVFrame *output) {
        av_frame_unref(output);
        check(av_hwframe_get_buffer(target.get(), output, 0));
        output->color_range = AVCOL_RANGE_MPEG;
        output->colorspace = AVCOL_SPC_BT470BG;
        VAProcPipelineParameterBuffer pipeline{};
        pipeline.surface = from;
        pipeline.surface_region = &region;
        pipeline.output_background_color = 0xff000000;
        pipeline.filter_flags = VA_FILTER_SCALING_DEFAULT;
        pipeline.output_color_standard = VAProcColorStandardBT601;
        pipeline.input_color_properties.color_range = VA_SOURCE_RANGE_FULL;
        pipeline.output_color_properties.color_range = VA_SOURCE_RANGE_REDUCED;
        const auto to = surface(*output);
        VABufferID buffer = VA_INVALID_ID;
        check_va(vaCreateBuffer(display, context, VAProcPipelineParameterBufferType,
                                sizeof(pipeline), 1, &pipeline, &buffer),
                 "vaCreateBuffer");
        auto status = vaBeginPicture(display, context, to);
        if (status == VA_STATUS_SUCCESS) {
            status = vaRenderPicture(display, context, &buffer, 1);
            const auto ended = vaEndPicture(display, context);
            if (status == VA_STATUS_SUCCESS)
                status = ended;
        }
        vaDestroyBuffer(display, buffer);
        check_va(status, "VAAPI color conversion");
    }
};
VaapiConverter::VaapiConverter(std::uint32_t width, std::uint32_t height)
    : impl_(std::make_unique<Impl>(width, height)) {}
VaapiConverter::~VaapiConverter() = default;
AVBufferRef *VaapiConverter::frames() const {
    return impl_->target.get();
}
void VaapiConverter::convert(const PackedPixels &pixels, AVFrame *output) {
    auto &s = *impl_;
    if (!valid_pixels(pixels))
        throw std::invalid_argument("invalid VAAPI source pixels");
    const auto format = pixels.order == PixelOrder::bgrx ? AV_PIX_FMT_BGR0 : AV_PIX_FMT_RGB0;
    const Dimensions size{pixels.width, pixels.height};
    const int w = static_cast<int>(size.width), h = static_cast<int>(size.height);
    if (!s.source || s.source_size != size || s.source_order != pixels.order) {
        av_frame_unref(s.uploaded.get());
        s.source = s.pool(format, w, h, 1);
        check(av_hwframe_get_buffer(s.source.get(), s.uploaded.get(), 0));
        s.source_size = size;
        s.source_order = pixels.order;
    }
    auto &from = *s.borrowed;
    from.format = format;
    from.width = w;
    from.height = h;
    // FFmpeg only reads the source of a transfer.
    from.data[0] = reinterpret_cast<std::uint8_t *>(const_cast<std::byte *>(pixels.bytes.data()));
    from.linesize[0] = static_cast<int>(pixels.stride);
    const auto copied = av_hwframe_transfer_data(s.uploaded.get(), &from, 0);
    from.data[0] = nullptr;
    check(copied);
    s.process(surface(*s.uploaded),
              {0, 0, static_cast<std::uint16_t>(w), static_cast<std::uint16_t>(h)}, output);
}
void VaapiConverter::convert(const DmaBufPixels &pixels, AVFrame *output) {
    auto &s = *impl_;
    if (!valid_pixels(pixels))
        throw std::invalid_argument("invalid VAAPI DMA-BUF");
    const bool bgrx = pixels.order == PixelOrder::bgrx;
    VADRMPRIMESurfaceDescriptor description{};
    description.fourcc = bgrx ? VA_FOURCC_BGRX : VA_FOURCC_RGBX;
    description.width = pixels.buffer.width;
    description.height = pixels.buffer.height;
    description.num_objects = 1;
    const auto size = lseek(pixels.fd, 0, SEEK_END); // How a DMA-BUF reports its size.
    if (size <= 0 || size > 64 * 1024 * 1024)
        throw std::invalid_argument("invalid VAAPI DMA-BUF size");
    description.objects[0] = {pixels.fd, static_cast<std::uint32_t>(size), pixels.modifier};
    description.num_layers = 1;
    description.layers[0].drm_format = bgrx ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_XBGR8888;
    description.layers[0].num_planes = pixels.plane_count;
    for (std::uint32_t i = 0; i < pixels.plane_count; ++i) {
        description.layers[0].offset[i] = pixels.planes[i].offset;
        description.layers[0].pitch[i] = pixels.planes[i].stride;
    }
    VASurfaceAttrib attributes[2]{};
    attributes[0].type = VASurfaceAttribMemoryType;
    attributes[0].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attributes[0].value.type = VAGenericValueTypeInteger;
    attributes[0].value.value.i = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2;
    attributes[1].type = VASurfaceAttribExternalBufferDescriptor;
    attributes[1].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attributes[1].value.type = VAGenericValueTypePointer;
    attributes[1].value.value.p = &description;
    struct Imported {
        VADisplay display;
        VASurfaceID id = VA_INVALID_ID;
        ~Imported() {
            if (id != VA_INVALID_ID)
                vaDestroySurfaces(display, &id, 1);
        }
    } imported{s.display};
    check_va(vaCreateSurfaces(s.display, VA_RT_FORMAT_RGB32, pixels.buffer.width,
                              pixels.buffer.height, &imported.id, 1, attributes, 2),
             "VAAPI cannot import the captured buffer");
    s.process(imported.id,
              {static_cast<std::int16_t>(pixels.x), static_cast<std::int16_t>(pixels.y),
               static_cast<std::uint16_t>(pixels.width), static_cast<std::uint16_t>(pixels.height)},
              output);
    // The compositor may draw into its buffer again as soon as this returns.
    check_va(vaSyncSurface(s.display, surface(*output)), "vaSyncSurface");
}
std::vector<std::uint64_t> vaapi_import_modifiers() {
    const VaapiConverter converter(64, 64); // Fails here if the GPU is unusable.
    // libva cannot list the layouts that it imports. Linear is the common one, and
    // the compositor's copy into it costs no CPU time.
    return {DRM_FORMAT_MOD_LINEAR};
}
} // namespace cloudy
