#include "codec/h264.hpp"
#include "common/bitrate.hpp"
#include "media/raw_frame.hpp"
#ifdef CLOUDY_VAAPI
#include "codec/vaapi.hpp"
#endif
#ifdef CLOUDY_NVIDIA_IMPORT
#include "codec/nvidia.hpp"
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}
#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
namespace cloudy {
CodecBackend parse_codec_backend(std::string_view name) {
    if (name == "software")
        return CodecBackend::software;
    if (name == "nvidia")
        return CodecBackend::nvidia;
    if (name == "vaapi")
        return CodecBackend::vaapi;
    throw std::invalid_argument("codec must be software, nvidia, or vaapi");
}
namespace {
struct ContextDelete {
    void operator()(AVCodecContext *p) const {
        avcodec_free_context(&p);
    }
};
struct FrameDelete {
    void operator()(AVFrame *p) const {
        av_frame_free(&p);
    }
};
struct PacketDelete {
    void operator()(AVPacket *p) const {
        av_packet_free(&p);
    }
};
struct ScaleDelete {
    void operator()(SwsContext *p) const {
        sws_freeContext(p);
    }
};
using Context = std::unique_ptr<AVCodecContext, ContextDelete>;
using Frame = std::unique_ptr<AVFrame, FrameDelete>;
using Packet = std::unique_ptr<AVPacket, PacketDelete>;
using Scale = std::unique_ptr<SwsContext, ScaleDelete>;
void check(int result) {
    if (result < 0) {
        char message[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(result, message, sizeof(message));
        throw std::runtime_error(std::string("FFmpeg: ") + message);
    }
}
bool dimensions(std::uint32_t w, std::uint32_t h) {
    return w >= 2 && h >= 2 && w <= video_limit.width && h <= video_limit.height;
}
// Macroblock-aligned size of the largest supported picture.
constexpr int max_coded_width = 1920, max_coded_height = 1088;
constexpr std::uint32_t independent_format = 0x00010001, dependent_format = 0x00010002;
constexpr unsigned max_slices = 4;
enum class AccessUnit { invalid, independent, dependent };
AccessUnit inspect(std::span<const std::byte> bytes) {
    auto prefix = [&](std::size_t i) -> std::size_t {
        if (i + 3 > bytes.size() || bytes[i] != std::byte{} || bytes[i + 1] != std::byte{})
            return 0;
        if (bytes[i + 2] == std::byte{1})
            return 3;
        if (i + 4 <= bytes.size() && bytes[i + 2] == std::byte{} && bytes[i + 3] == std::byte{1})
            return 4;
        return 0;
    };
    bool sps = false, pps = false, idr = false, slice = false;
    std::size_t offset = 0;
    unsigned units = 0;
    while (offset < bytes.size()) {
        const auto start = prefix(offset);
        if (!start || offset + start >= bytes.size() || ++units > 8)
            return AccessUnit::invalid;
        const auto header = std::to_integer<unsigned>(bytes[offset + start]);
        if (header & 0x80)
            return AccessUnit::invalid;
        switch (header & 31) {
        case 7:
            if (sps || pps || idr || slice)
                return AccessUnit::invalid;
            sps = true;
            break;
        case 8:
            if (!sps || pps || idr || slice)
                return AccessUnit::invalid;
            pps = true;
            break;
        case 5:
            if (!pps || slice)
                return AccessUnit::invalid;
            idr = true;
            break;
        case 1:
            if (sps || pps || idr)
                return AccessUnit::invalid;
            slice = true;
            break;
        case 6:
        case 9:
            if (idr || slice)
                return AccessUnit::invalid;
            break;
        default:
            return AccessUnit::invalid;
        }
        offset += start + 1;
        while (offset < bytes.size() && !prefix(offset))
            ++offset;
    }
    if (sps && pps && idr)
        return AccessUnit::independent;
    return slice ? AccessUnit::dependent : AccessUnit::invalid;
}
// Splitting a picture between threads shortens encoding without delaying output.
// Small pictures are not worth the synchronization.
int encoder_threads(std::uint32_t width, std::uint32_t height) {
    if (std::uint64_t(width) * height < 640 * 360)
        return 1;
    return static_cast<int>(std::clamp(std::thread::hardware_concurrency() / 2, 1U, max_slices));
}
Context context(const AVCodec *codec) {
    if (!codec)
        throw std::runtime_error("required H.264 codec is unavailable in this FFmpeg build");
    Context result(avcodec_alloc_context3(codec));
    if (!result)
        throw std::bad_alloc();
    result->thread_count = 1;
    result->max_pixels = max_coded_width * max_coded_height;
    return result;
}
Frame frame() {
    Frame result(av_frame_alloc());
    if (!result)
        throw std::bad_alloc();
    return result;
}
Packet packet() {
    Packet result(av_packet_alloc());
    if (!result)
        throw std::bad_alloc();
    return result;
}
// Kept until the program ends. Without it, every new NVENC encoder connects to the GPU
// again, which pauses a stream for about 200 ms whenever its size changes.
AVBufferRef *nvidia_device() {
    struct Device {
        AVBufferRef *reference = nullptr;
        Device() {
            check(av_hwdevice_ctx_create(&reference, AV_HWDEVICE_TYPE_CUDA, nullptr, nullptr, 0));
        }
        Device(const Device &) = delete;
        Device &operator=(const Device &) = delete;
        ~Device() {
            av_buffer_unref(&reference);
        }
    };
    static const Device device;
    auto *result = av_buffer_ref(device.reference);
    if (!result)
        throw std::bad_alloc();
    return result;
}
} // namespace
struct H264Encoder::Impl {
    Context ctx;
    Frame input = frame();
    Frame source = frame();
    Packet output = packet();
    Scale scale;
    std::uint32_t width, height;
    unsigned fps;
    CodecBackend backend;
    FrameCoding coding;
    std::int64_t pts = 0;
    // Intel's low-power entry point leaves the 3D engine to the desktop and games.
    bool force_key = false, low_power = true;
    std::vector<std::byte> padded;
#ifdef CLOUDY_VAAPI
    std::unique_ptr<VaapiConverter> converter;
#endif
#ifdef CLOUDY_NVIDIA_IMPORT
    std::unique_ptr<NvidiaConverter> importer; // Only for pictures in GPU buffers.
#endif
    Impl(std::uint32_t w, std::uint32_t h, unsigned rate, CodecBackend selected,
         std::uint32_t bitrate, FrameCoding frames, [[maybe_unused]] bool gpu_buffers)
        : width(w), height(h), fps(rate), backend(selected), coding(frames) {
        if (!dimensions(w, h) || fps < 1 || fps > 60)
            throw std::invalid_argument(
                "H.264 requires 2x2 through 1920x1080 pixels and 1..60 FPS");
        if (bitrate && (bitrate < min_bitrate || bitrate > max_bitrate))
            throw std::invalid_argument("adaptive bitrate must be 128..8000 kbps");
#ifdef CLOUDY_VAAPI
        if (backend == CodecBackend::vaapi)
            converter = std::make_unique<VaapiConverter>(w & ~1U, h & ~1U);
#else
        if (backend == CodecBackend::vaapi)
            throw std::runtime_error("this build does not include VAAPI");
#endif
#ifdef CLOUDY_NVIDIA_IMPORT
        if (backend == CodecBackend::nvidia && gpu_buffers) {
            struct Reference {
                AVBufferRef *device = nvidia_device();
                ~Reference() {
                    av_buffer_unref(&device);
                }
            } const reference;
            importer = std::make_unique<NvidiaConverter>(reference.device, w & ~1U, h & ~1U);
            open(bitrate);
            return; // The importer supplies pictures.
        }
#endif
        open(bitrate);
        if (backend == CodecBackend::vaapi)
            return; // The converter supplies pictures.
        input->format = ctx->pix_fmt;
        input->width = ctx->width;
        input->height = ctx->height;
        check(av_frame_get_buffer(input.get(), 32));
    }
    void open(std::uint32_t bitrate) {
        const auto *codec =
            avcodec_find_encoder_by_name(backend == CodecBackend::nvidia  ? "h264_nvenc"
                                         : backend == CodecBackend::vaapi ? "h264_vaapi"
                                                                          : "libx264");
        ctx = context(codec);
        ctx->width = static_cast<int>(width & ~1U);
        ctx->height = static_cast<int>(height & ~1U);
        ctx->pix_fmt = AV_PIX_FMT_YUV420P;
        ctx->time_base = AVRational{1, static_cast<int>(fps)};
        ctx->framerate = AVRational{static_cast<int>(fps), 1};
        // Keyframes come only on request, so an idle screen costs almost nothing.
        const bool intra = coding == FrameCoding::intra;
        ctx->gop_size = intra ? 1 : std::numeric_limits<int>::max();
        ctx->max_b_frames = 0;
        ctx->color_range = AVCOL_RANGE_MPEG;
        ctx->colorspace = AVCOL_SPC_BT470BG;
        if (backend == CodecBackend::nvidia) {
            ctx->hw_device_ctx = nvidia_device();
#ifdef CLOUDY_NVIDIA_IMPORT
            if (importer) {
                ctx->pix_fmt = AV_PIX_FMT_CUDA;
                ctx->hw_frames_ctx = av_buffer_ref(importer->frames());
                if (!ctx->hw_frames_ctx)
                    throw std::bad_alloc();
            }
#endif
            check(av_opt_set(ctx->priv_data, "preset", "p1", 0));
            check(av_opt_set(ctx->priv_data, "tune", "ull", 0));
            check(av_opt_set(ctx->priv_data, "profile", "baseline", 0));
            if (bitrate) {
                check(av_opt_set(ctx->priv_data, "rc", "vbr", 0));
                limit(bitrate);
            } else {
                check(av_opt_set(ctx->priv_data, "rc", "constqp", 0));
                check(av_opt_set_int(ctx->priv_data, "qp", 23, 0));
            }
            check(av_opt_set_int(ctx->priv_data, "surfaces", 2, 0));
            check(av_opt_set_int(ctx->priv_data, "delay", 0, 0));
            check(av_opt_set_int(ctx->priv_data, "zerolatency", 1, 0));
            check(av_opt_set_int(ctx->priv_data, "rc-lookahead", 0, 0));
            check(av_opt_set_int(ctx->priv_data, "forced-idr", 1, 0));
            if (!intra)
                ctx->gop_size = -1; // NVENC's infinite GOP.
#ifdef CLOUDY_VAAPI
        } else if (backend == CodecBackend::vaapi) {
            ctx->pix_fmt = AV_PIX_FMT_VAAPI;
            ctx->hw_frames_ctx = av_buffer_ref(converter->frames());
            if (!ctx->hw_frames_ctx)
                throw std::bad_alloc();
            check(av_opt_set_int(ctx->priv_data, "async_depth", 1, 0));
            check(av_opt_set(ctx->priv_data, "sei", "0", 0));
            check(av_opt_set_int(ctx->priv_data, "low_power", low_power, 0));
            if (bitrate) {
                // VBR, because CBR pads a still picture up to the full bitrate.
                check(av_opt_set(ctx->priv_data, "rc_mode", "VBR", 0));
                limit(bitrate);
            } else {
                check(av_opt_set(ctx->priv_data, "rc_mode", "CQP", 0));
                check(av_opt_set_int(ctx->priv_data, "qp", 23, 0));
                // Nothing limits the bitrate here, and CABAC at high bitrates takes a
                // CPU decoder longer than a frame. CAVLC costs about 13% more bits.
                check(av_opt_set(ctx->priv_data, "coder", "cavlc", 0));
            }
#endif
        } else {
            check(av_opt_set(ctx->priv_data, "preset", "ultrafast", 0));
            check(av_opt_set(ctx->priv_data, "tune", "zerolatency", 0));
            if (bitrate)
                limit(bitrate);
            else
                check(av_opt_set(ctx->priv_data, "crf", "23", 0));
            const auto threads = encoder_threads(width, height);
            const auto parameters = std::string("repeat-headers=1:annexb=1:") +
                                    (intra ? "keyint=1" : "keyint=infinite:scenecut=0") +
                                    (threads > 1 ? ":sliced-threads=1" : "") +
                                    ":threads=" + std::to_string(threads);
            check(av_opt_set(ctx->priv_data, "x264-params", parameters.c_str(), 0));
            check(av_opt_set_int(ctx->priv_data, "forced-idr", 1, 0));
        }
        const auto opened = avcodec_open2(ctx.get(), codec, nullptr);
        if (opened < 0 && backend == CodecBackend::vaapi && low_power) {
            low_power = false; // Other GPUs have only the normal entry point.
            open(bitrate);
            return;
        }
        check(opened);
    }
    void limit(std::uint32_t bitrate) {
        ctx->bit_rate = bitrate;
        ctx->rc_max_rate = bitrate;
        ctx->rc_buffer_size = buffer_size(bitrate);
    }
    // One frame of buffering keeps intra frames equal. Dependent coding needs
    // room for a keyframe that is several times larger than the average. That
    // keyframe is no smaller at high frame rates, so four frames count as at
    // least 133 ms; less makes VAAPI blur the picture and never recover.
    int buffer_size(std::uint32_t bitrate) const {
        return static_cast<int>(coding == FrameCoding::intra ? bitrate / fps
                                                             : bitrate / std::min(fps, 30U) * 4);
    }
    void load(const std::byte *data, std::uint32_t w, std::uint32_t h, std::uint32_t stride,
              AVPixelFormat format) {
        if (ctx->hw_frames_ctx)
            throw std::logic_error("this encoder was opened for GPU buffers");
        check(av_frame_make_writable(input.get()));
        const auto wide = static_cast<int>(w), high = static_cast<int>(h);
        auto &from = *source;
        if (!scale || from.width != wide || from.height != high || from.format != format)
            open_scale(wide, high, format);
        from.width = wide;
        from.height = high;
        from.format = format;
        // Lent for this call only. libswscale would copy a picture that has no
        // reference count, so give it one that frees nothing.
        auto *pixels = reinterpret_cast<std::uint8_t *>(const_cast<std::byte *>(data));
        from.buf[0] = av_buffer_create(
            pixels, std::size_t(stride) * h, [](void *, std::uint8_t *) {}, nullptr,
            AV_BUFFER_FLAG_READONLY);
        if (!from.buf[0])
            throw std::bad_alloc();
        from.data[0] = pixels;
        from.linesize[0] = static_cast<int>(stride);
        const auto result = sws_scale_frame(scale.get(), input.get(), &from);
        av_buffer_unref(&from.buf[0]);
        from.data[0] = nullptr;
        check(result);
    }
    void open_scale(int w, int h, AVPixelFormat format) {
        scale.reset(sws_alloc_context());
        if (!scale)
            throw std::bad_alloc();
        const auto set = [&](const char *name, std::int64_t value) {
            check(av_opt_set_int(scale.get(), name, value, 0));
        };
        set("srcw", w);
        set("srch", h);
        set("src_format", format);
        set("dstw", ctx->width);
        set("dsth", ctx->height);
        set("dst_format", ctx->pix_fmt);
        set("sws_flags", SWS_FAST_BILINEAR);
        set("threads", encoder_threads(width, height));
        if (const auto result = sws_init_context(scale.get(), nullptr, nullptr); result < 0) {
            scale.reset();
            check(result);
        }
    }
    std::size_t submit(std::span<std::byte> output, bool key);
};
H264Encoder::H264Encoder(std::uint32_t w, std::uint32_t h, unsigned fps, CodecBackend backend,
                         std::uint32_t bitrate, FrameCoding coding, bool gpu_buffers)
    : impl_(std::make_unique<Impl>(w, h, fps, backend, bitrate, coding, gpu_buffers)) {}
H264Encoder::~H264Encoder() = default;
void H264Encoder::set_bitrate(std::uint32_t bitrate) {
    auto &s = *impl_;
    if (!s.ctx->rc_max_rate || bitrate < min_bitrate || bitrate > max_bitrate)
        throw std::invalid_argument("bitrate changes require an adaptive encoder");
    if (s.backend == CodecBackend::software) {
        s.limit(bitrate);
        return;
    }
    // FFmpeg fixes the VAAPI rate when the encoder opens, and restarts NVENC to change its
    // rate. Both cost a keyframe. Follow every reduction, but let small increases add up.
    const auto current = s.ctx->rc_max_rate;
    if (bitrate < current ||
        (bitrate > current && (bitrate >= current + current / 4 || bitrate == max_bitrate))) {
        if (s.backend == CodecBackend::nvidia)
            s.limit(bitrate); // Applied before the next picture.
        else
            s.open(bitrate);
        s.force_key = true;
    }
}
std::string_view H264Encoder::name() const {
    return impl_->ctx->codec->name;
}
std::size_t H264Encoder::encode(std::span<const std::byte> rgb, std::span<std::byte> output,
                                bool key) {
    auto &s = *impl_;
    if (rgb.size() != std::size_t(s.width) * s.height * 3)
        throw std::invalid_argument("invalid H.264 encode buffer size");
#ifdef CLOUDY_VAAPI
    if (s.converter) { // Only synthetic video is RGB24, so an extra copy is acceptable.
        s.padded.resize(std::size_t(s.width) * s.height * 4);
        for (std::size_t i = 0; i < std::size_t(s.width) * s.height; ++i)
            for (std::size_t c = 0; c < 3; ++c)
                s.padded[i * 4 + c] = rgb[i * 3 + c];
        s.converter->convert(
            PackedPixels{s.padded, s.width, s.height, s.width * 4, PixelOrder::rgbx},
            s.input.get());
        return s.submit(output, key);
    }
#endif
    s.load(rgb.data(), s.width, s.height, s.width * 3, AV_PIX_FMT_RGB24);
    return s.submit(output, key);
}
std::size_t H264Encoder::encode(const PackedPixels &source, std::span<std::byte> output, bool key) {
    if (!valid_pixels(source))
        throw std::invalid_argument("invalid H.264 source pixels");
#ifdef CLOUDY_VAAPI
    if (impl_->converter) {
        impl_->converter->convert(source, impl_->input.get());
        return impl_->submit(output, key);
    }
#endif
    impl_->load(source.bytes.data(), source.width, source.height, source.stride,
                source.order == PixelOrder::bgrx ? AV_PIX_FMT_BGR0 : AV_PIX_FMT_RGB0);
    return impl_->submit(output, key);
}
std::size_t H264Encoder::encode([[maybe_unused]] const DmaBufPixels &source,
                                [[maybe_unused]] std::span<std::byte> output,
                                [[maybe_unused]] bool key) {
#ifdef CLOUDY_VAAPI
    if (impl_->converter) {
        impl_->converter->convert(source, impl_->input.get());
        return impl_->submit(output, key);
    }
#endif
#ifdef CLOUDY_NVIDIA_IMPORT
    if (impl_->importer) {
        impl_->importer->convert(source, impl_->input.get());
        return impl_->submit(output, key);
    }
#endif
    throw std::logic_error("this encoder was not opened for GPU buffers");
}
std::size_t H264Encoder::repeat(std::span<std::byte> output, bool key) {
    if (!impl_->pts)
        throw std::logic_error("no picture to repeat");
    return impl_->submit(output, key);
}
std::size_t H264Encoder::Impl::submit(std::span<std::byte> target, bool key) {
    if (target.size() < h264_capacity)
        throw std::invalid_argument("invalid H.264 encode buffer size");
    const bool forced = std::exchange(force_key, false); // Any keyframe satisfies it.
    key = key || forced || coding == FrameCoding::intra || !pts;
    input->pict_type = key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    input->pts = pts++;
    check(avcodec_send_frame(ctx.get(), input.get()));
    av_packet_unref(output.get());
    check(avcodec_receive_packet(ctx.get(), output.get()));
    const auto size = static_cast<std::size_t>(output->size);
    if (size == 0 || size > h264_capacity - raw_header_size)
        throw std::runtime_error("H.264 encoder violated the frame size limit");
    const auto unit = inspect({reinterpret_cast<const std::byte *>(output->data), size});
    if (unit == AccessUnit::invalid || (key && unit != AccessUnit::independent))
        throw std::runtime_error("H.264 encoder emitted an unexpected access unit");
    std::memcpy(target.data() + raw_header_size, output->data, size);
    const auto result = target.first(size + raw_header_size);
    raw_detail::put(result, 0, 0x4c483236);
    raw_detail::put(result, 4,
                    unit == AccessUnit::independent ? independent_format : dependent_format);
    raw_detail::put(result, 8, static_cast<std::uint32_t>(ctx->width));
    raw_detail::put(result, 12, static_cast<std::uint32_t>(ctx->height));
    raw_detail::put(result, 16, raw_detail::checksum(result));
    av_packet_unref(output.get());
    if (avcodec_receive_packet(ctx.get(), output.get()) != AVERROR(EAGAIN))
        throw std::runtime_error("H.264 encoder buffered unexpected output");
    return result.size();
}
std::vector<std::uint64_t> importable_modifiers([[maybe_unused]] CodecBackend backend) {
#ifdef CLOUDY_VAAPI
    if (backend == CodecBackend::vaapi)
        return vaapi_import_modifiers();
#else
    if (backend == CodecBackend::vaapi)
        throw std::runtime_error("this build does not include VAAPI");
#endif
#ifdef CLOUDY_NVIDIA_IMPORT
    if (backend == CodecBackend::nvidia) {
        auto *device = nvidia_device();
        auto result = nvidia_import_modifiers(device);
        av_buffer_unref(&device);
        return result;
    }
#endif
    return {};
}
bool is_dependent_frame(std::span<const std::byte> encoded) {
    return encoded.size() > raw_header_size && raw_detail::get(encoded, 4) == dependent_format;
}
struct H264Decoder::Impl {
    Context ctx;
    Frame output = frame();
    Frame downloaded = frame();
    Packet input = packet();
    Frame extra = frame();
    Scale scale;
    CodecBackend backend;
    bool hardware_failed = false;
    bool needs_reset = false;
    bool needs_key = true;
    AVPixelFormat hardware() const {
        return backend == CodecBackend::nvidia  ? AV_PIX_FMT_CUDA
               : backend == CodecBackend::vaapi ? AV_PIX_FMT_VAAPI
                                                : AV_PIX_FMT_NONE;
    }
    static AVPixelFormat hardware_format(AVCodecContext *ctx,
                                         const AVPixelFormat *formats) noexcept {
        auto &self = *static_cast<Impl *>(ctx->opaque);
        self.hardware_failed = false;
        const auto wanted = self.hardware();
        bool offered = false;
        for (const auto *p = formats; *p != AV_PIX_FMT_NONE; ++p)
            if (*p == wanted)
                offered = true;
        if (!offered || ctx->coded_width <= 0 || ctx->coded_width > max_coded_width ||
            ctx->coded_height <= 0 || ctx->coded_height > max_coded_height ||
            ctx->sw_pix_fmt != AV_PIX_FMT_YUV420P)
            return AV_PIX_FMT_NONE;
        AVBufferRef *frames = nullptr;
        if (avcodec_get_hw_frames_parameters(ctx, ctx->hw_device_ctx, wanted, &frames) < 0) {
            self.hardware_failed = true;
            return AV_PIX_FMT_NONE;
        }
        auto *pool = reinterpret_cast<AVHWFramesContext *>(frames->data);
        if (pool->initial_pool_size < 0 || pool->initial_pool_size > 8 ||
            pool->width > max_coded_width || pool->height > max_coded_height ||
            pool->sw_format != AV_PIX_FMT_NV12) {
            av_buffer_unref(&frames);
            return AV_PIX_FMT_NONE;
        }
        pool->initial_pool_size = 8;
        if (av_hwframe_ctx_init(frames) < 0) {
            av_buffer_unref(&frames);
            self.hardware_failed = true;
            return AV_PIX_FMT_NONE;
        }
        ctx->hw_frames_ctx = frames;
        self.hardware_failed = false;
        return wanted;
    }
    const char *label() const {
        return backend == CodecBackend::nvidia ? "NVDEC" : "VAAPI decoding";
    }
    void open_context() {
        const auto *codec = avcodec_find_decoder_by_name("h264");
        auto old = std::move(ctx);
        ctx = context(codec);
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx->err_recognition = AV_EF_EXPLODE | AV_EF_CAREFUL;
        if (backend != CodecBackend::software) {
            const auto type =
                backend == CodecBackend::nvidia ? AV_HWDEVICE_TYPE_CUDA : AV_HWDEVICE_TYPE_VAAPI;
            bool supported = false;
            for (int i = 0; const auto *config = avcodec_get_hw_config(codec, i); ++i)
                if (config->device_type == type && config->pix_fmt == hardware() &&
                    (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
                    supported = true;
            if (!supported)
                throw std::runtime_error(std::string(label()) +
                                         " is unavailable in this FFmpeg build");
            if (old && old->hw_device_ctx) {
                ctx->hw_device_ctx = av_buffer_ref(old->hw_device_ctx);
                if (!ctx->hw_device_ctx)
                    throw std::bad_alloc();
            } else {
                check(av_hwdevice_ctx_create(&ctx->hw_device_ctx, type, nullptr, nullptr, 0));
            }
            ctx->opaque = this;
            ctx->get_format = hardware_format;
            ctx->extra_hw_frames = 0;
        }
        check(avcodec_open2(ctx.get(), codec, nullptr));
        hardware_failed = false;
        needs_reset = false;
    }
    explicit Impl(CodecBackend selected) : backend(selected) {
        open_context();
        check(av_new_packet(input.get(), static_cast<int>(h264_capacity)));
    }
};
H264Decoder::H264Decoder(CodecBackend backend) : impl_(std::make_unique<Impl>(backend)) {}
H264Decoder::~H264Decoder() = default;
std::string_view H264Decoder::name() const {
    return impl_->backend == CodecBackend::nvidia  ? "h264+nvdec"
           : impl_->backend == CodecBackend::vaapi ? "h264+vaapi"
                                                   : "h264";
}
void H264Decoder::lose_reference() {
    impl_->needs_key = true;
}
bool H264Decoder::needs_key() const {
    return impl_->needs_key;
}
std::optional<VideoFrame> H264Decoder::decode(std::span<const std::byte> encoded) {
    auto &s = *impl_;
    if (encoded.size() <= raw_header_size || encoded.size() > h264_capacity ||
        raw_detail::get(encoded, 0) != 0x4c483236 ||
        raw_detail::checksum(encoded) != raw_detail::get(encoded, 16)) {
        s.needs_key = true;
        return {};
    }
    const auto format = raw_detail::get(encoded, 4);
    const auto unit = inspect(encoded.subspan(raw_header_size));
    const auto w = raw_detail::get(encoded, 8), h = raw_detail::get(encoded, 12);
    const bool key = format == independent_format;
    if ((key ? unit != AccessUnit::independent
             : format != dependent_format || unit != AccessUnit::dependent) ||
        !dimensions(w, h) || (w & 1) || (h & 1)) {
        s.needs_key = true;
        return {};
    }
    if (!key && s.needs_key)
        return {};
    av_frame_unref(s.output.get());
    if (s.needs_reset)
        s.open_context();
    if (key)
        avcodec_flush_buffers(s.ctx.get());
    s.input->size = static_cast<int>(encoded.size() - raw_header_size);
    std::memcpy(s.input->data, encoded.data() + raw_header_size, encoded.size() - raw_header_size);
    std::memset(s.input->data + s.input->size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    s.needs_reset = true;
    s.needs_key = true;
    const auto sent = avcodec_send_packet(s.ctx.get(), s.input.get());
    const auto received = sent < 0 ? sent : avcodec_receive_frame(s.ctx.get(), s.output.get());
    if (s.hardware_failed)
        throw std::runtime_error(std::string(s.label()) +
                                 ": device or frame-pool initialization failed");
    if (received < 0)
        return {};
    const auto &f = *s.output;
    const bool hardware = s.backend != CodecBackend::software;
    if (f.width != static_cast<int>(w) || f.height != static_cast<int>(h) ||
        f.format != (hardware ? s.hardware() : AV_PIX_FMT_YUV420P) ||
        (key && !(f.flags & AV_FRAME_FLAG_KEY)) || f.decode_error_flags ||
        (f.flags & AV_FRAME_FLAG_CORRUPT))
        return {};
    const AVFrame *pixels = &f;
    if (hardware) {
        auto &d = *s.downloaded;
        if (d.width != f.width || d.height != f.height) {
            av_frame_unref(&d);
            d.format = AV_PIX_FMT_NV12;
            d.width = f.width;
            d.height = f.height;
            check(av_frame_get_buffer(&d, 32));
        }
        check(av_hwframe_transfer_data(&d, s.output.get(), 0));
        pixels = &d;
    }
    // A second output would mean the decoder is delaying frames. The spare frame
    // keeps the borrowed picture in s.output valid.
    if (avcodec_receive_frame(s.ctx.get(), s.extra.get()) != AVERROR(EAGAIN)) {
        av_frame_unref(s.extra.get());
        return {};
    }
    s.needs_reset = false;
    s.needs_key = false;
    return VideoFrame{w,
                      h,
                      hardware ? PlaneLayout::nv12 : PlaneLayout::i420,
                      {pixels->data[0], pixels->data[1], pixels->data[2]},
                      {pixels->linesize[0], pixels->linesize[1], pixels->linesize[2]}};
}
void H264Decoder::to_rgb(const VideoFrame &frame, std::span<std::byte> rgb) {
    if (rgb.size() < std::size_t(frame.width) * frame.height * 3)
        throw std::invalid_argument("RGB buffer is smaller than the decoded frame");
    auto &scale = impl_->scale;
    const int w = static_cast<int>(frame.width), h = static_cast<int>(frame.height);
    scale.reset(sws_getCachedContext(
        scale.release(), w, h,
        frame.layout == PlaneLayout::nv12 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV420P, w, h,
        AV_PIX_FMT_RGB24, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr));
    if (!scale)
        throw std::runtime_error("cannot create decoded RGB conversion");
    const std::uint8_t *source[4] = {frame.planes[0], frame.planes[1], frame.planes[2]};
    const int source_strides[4] = {frame.strides[0], frame.strides[1], frame.strides[2]};
    std::uint8_t *target[4] = {reinterpret_cast<std::uint8_t *>(rgb.data())};
    const int target_strides[4] = {w * 3};
    check(sws_scale(scale.get(), source, source_strides, 0, h, target, target_strides));
}
std::optional<DecodedSize> H264Decoder::decode(std::span<const std::byte> encoded,
                                               std::span<std::byte> rgb) {
    if (encoded.size() > raw_header_size &&
        rgb.size() < std::uint64_t(3) * raw_detail::get(encoded, 8) * raw_detail::get(encoded, 12))
        return {};
    const auto frame = decode(encoded);
    if (!frame)
        return {};
    to_rgb(*frame, rgb);
    return DecodedSize{frame->width, frame->height};
}
} // namespace cloudy
