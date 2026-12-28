#include "capture/capture.hpp"
#include "capture/linux/context.hpp"
#include "capture/linux/portal.hpp"
#include "common/runtime.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <utility>
namespace cloudy {
namespace {
struct PwRuntime {
    PwRuntime() {
        pw_init(nullptr, nullptr);
    }
    ~PwRuntime() {
        pw_deinit();
    }
};
struct LoopDelete {
    void operator()(pw_thread_loop *p) const {
        pw_thread_loop_destroy(p);
    }
};
struct CoreDelete {
    void operator()(pw_core *p) const {
        pw_core_disconnect(p);
    }
};
struct StreamDelete {
    void operator()(pw_stream *p) const {
        pw_stream_destroy(p);
    }
};
struct Listener {
    spa_hook hook{};
    bool attached = false;
    ~Listener() {
        if (attached)
            spa_hook_remove(&hook);
    }
};
struct LoopLock {
    pw_thread_loop *loop;
    explicit LoopLock(pw_thread_loop *p) : loop(p) {
        pw_thread_loop_lock(loop);
    }
    ~LoopLock() {
        pw_thread_loop_unlock(loop);
    }
    LoopLock(const LoopLock &) = delete;
    LoopLock &operator=(const LoopLock &) = delete;
};
// PipeWire runs on its own thread, which returns replaced buffers to the compositor
// at once and notes when each frame arrives, even while the caller encodes or sends.
// The loop lock guards everything that the callbacks touch.
class PipeWireCapture final : public ScreenCapture {
    PwRuntime runtime_;
    // Tests capture a local node instead of asking the user for a screen.
    const char *local_node_ = std::getenv("CLOUDY_TEST_PIPEWIRE_NODE");
    std::optional<PortalSession> portal_;
    std::unique_ptr<pw_thread_loop, LoopDelete> loop_{
        pw_thread_loop_new("cloudy-capture", nullptr)};
    std::unique_ptr<pw_context, ContextDelete> context_;
    std::unique_ptr<pw_core, CoreDelete> core_;
    std::unique_ptr<pw_stream, StreamDelete> stream_;
    Listener listener_;
    spa_video_info_raw format_{};
    std::array<char, 256> error_{};
    std::optional<CapturedFrame> ready_; // Newest frame, in pending_.
    pw_buffer *pending_ = nullptr;
    pw_buffer *loan_ = nullptr; // Read by the caller without the loop lock.
    std::mutex reading_;        // Held by the caller for as long as it has a loan.
    std::unique_lock<std::mutex> reader_{reading_, std::defer_lock};
    std::array<std::uint64_t, 16> arrivals_{};
    std::uint64_t arrived_ = 0;
    CaptureStats stats_;
    unsigned buffers_ = 0;
    bool gpu_ = false; // The negotiated format carries a modifier, so buffers are DMA-BUFs.
    void fail(const char *message) noexcept {
        std::snprintf(error_.data(), error_.size(), "screen capture stopped: %s", message);
        pw_thread_loop_signal(loop_.get(), false);
    }
    static void state(void *data, pw_stream_state previous, pw_stream_state current,
                      const char *error) {
        if (current == PW_STREAM_STATE_ERROR)
            static_cast<PipeWireCapture *>(data)->fail(error ? error : "PipeWire stream error");
        else if (current == PW_STREAM_STATE_UNCONNECTED && previous != PW_STREAM_STATE_UNCONNECTED)
            static_cast<PipeWireCapture *>(data)->fail("the stream disconnected");
    }
    static void added(void *data, pw_buffer *buffer) {
        auto &self = *static_cast<PipeWireCapture *>(data);
        const auto planes = buffer->buffer->n_datas;
        if (++self.buffers_ > 4 || planes < 1 || planes > (self.gpu_ ? 4U : 1U) ||
            buffer->buffer->datas[0].maxsize > 64U * 1024U * 1024U)
            self.fail("PipeWire exceeded the four-buffer or 64 MiB per-buffer limit");
    }
    static void removed(void *data, pw_buffer *buffer) {
        auto &self = *static_cast<PipeWireCapture *>(data);
        --self.buffers_;
        if (self.pending_ == buffer) {
            self.pending_ = nullptr;
            self.ready_.reset();
        }
        if (self.loan_ == buffer) {
            // PipeWire unmaps it next, so wait until the caller has finished reading.
            const std::lock_guard wait(self.reading_);
            self.loan_ = nullptr;
        }
    }
    static void parameter(void *data, std::uint32_t id, const spa_pod *param) {
        auto &self = *static_cast<PipeWireCapture *>(data);
        if (id != SPA_PARAM_Format || !param)
            return;
        spa_video_info_raw format{};
        if (spa_format_video_raw_parse(param, &format) < 0 || !format.size.width ||
            !format.size.height || format.size.width > 4096 || format.size.height > 2160 ||
            (format.format != SPA_VIDEO_FORMAT_BGRx && format.format != SPA_VIDEO_FORMAT_BGRA &&
             format.format != SPA_VIDEO_FORMAT_RGBx && format.format != SPA_VIDEO_FORMAT_RGBA)) {
            self.fail("unsupported screen format; requires packed 8-bit RGB, at most 4096x2160");
            return;
        }
        self.format_ = format;
        self.gpu_ = format.flags & SPA_VIDEO_FLAG_MODIFIER;
        std::array<std::byte, 1024> storage{};
        spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage.data(), storage.size());
        const auto stride = static_cast<int>(format.size.width * 4);
        const auto bytes = static_cast<int>(format.size.height * format.size.width * 4);
        const spa_pod *params[3];
        if (self.gpu_) // The driver decides the layout and number of planes.
            params[0] = static_cast<spa_pod *>(spa_pod_builder_add_object(
                &builder, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
                SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 4),
                SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_DmaBuf)));
        else
            params[0] = static_cast<spa_pod *>(spa_pod_builder_add_object(
                &builder, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
                SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 4),
                SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1), SPA_PARAM_BUFFERS_size,
                SPA_POD_Int(bytes), SPA_PARAM_BUFFERS_stride, SPA_POD_Int(stride),
                SPA_PARAM_BUFFERS_dataType,
                SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemPtr) | (1 << SPA_DATA_MemFd))));
        params[1] = static_cast<spa_pod *>(
            spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
                                       SPA_PARAM_META_type, SPA_POD_Id(SPA_META_VideoCrop),
                                       SPA_PARAM_META_size, SPA_POD_Int(sizeof(spa_meta_region))));
        params[2] = static_cast<spa_pod *>(
            spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
                                       SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
                                       SPA_PARAM_META_size, SPA_POD_Int(sizeof(spa_meta_header))));
        if (pw_stream_update_params(self.stream_.get(), params, 3) < 0)
            self.fail("PipeWire buffer negotiation failed");
    }
    using Pixels = std::optional<std::variant<PackedPixels, DmaBufPixels>>;
    static Pixels mapped_pixels(const spa_data &d, std::uint32_t x, std::uint32_t y,
                                std::uint32_t width, std::uint32_t height, PixelOrder order) {
        const auto stride = static_cast<std::uint32_t>(d.chunk->stride);
        const auto offset = std::size_t(y) * stride + std::size_t(x) * 4;
        if (!d.data || (d.type != SPA_DATA_MemPtr && d.type != SPA_DATA_MemFd) ||
            d.chunk->offset > d.maxsize || d.chunk->size > d.maxsize - d.chunk->offset ||
            offset > d.chunk->size)
            return {};
        const PackedPixels pixels{
            std::span(static_cast<const std::byte *>(d.data) + d.chunk->offset + offset,
                      d.chunk->size - offset),
            width, height, stride, order};
        if (!valid_pixels(pixels))
            return {};
        return pixels;
    }
    static Pixels gpu_pixels(const spa_buffer &buffer, const spa_video_info_raw &format,
                             std::uint32_t x, std::uint32_t y, std::uint32_t width,
                             std::uint32_t height, PixelOrder order) {
        DmaBufPixels pixels{static_cast<int>(buffer.datas[0].fd),
                            format.modifier,
                            {format.size.width, format.size.height},
                            x,
                            y,
                            width,
                            height,
                            buffer.n_datas,
                            {},
                            order};
        if (buffer.n_datas > pixels.planes.size())
            return {};
        struct stat first{};
        for (std::uint32_t i = 0; i < buffer.n_datas; ++i) {
            const auto &d = buffer.datas[i];
            struct stat current{};
            // Planes may use duplicate descriptors, but must share one buffer.
            if (d.type != SPA_DATA_DmaBuf || !d.chunk || d.chunk->stride <= 0 ||
                fstat(static_cast<int>(d.fd), i ? &current : &first) < 0 ||
                (i && (current.st_dev != first.st_dev || current.st_ino != first.st_ino)))
                return {};
            pixels.planes[i] = {d.chunk->offset, static_cast<std::uint32_t>(d.chunk->stride)};
        }
        if (!valid_pixels(pixels))
            return {};
        return pixels;
    }
    static void process(void *data) {
        auto &self = *static_cast<PipeWireCapture *>(data);
        pw_buffer *latest = nullptr;
        for (unsigned i = 0; i < 4; ++i) {
            auto *next = pw_stream_dequeue_buffer(self.stream_.get());
            if (!next)
                break;
            if (latest) {
                pw_stream_queue_buffer(self.stream_.get(), latest);
                ++self.stats_.superseded;
            }
            latest = next;
        }
        if (!latest)
            return;
        self.arrivals_[self.arrived_++ % self.arrivals_.size()] = now_us();
        if (self.pending_) {
            ++self.stats_.superseded;
            self.ready_.reset();
            pw_stream_queue_buffer(self.stream_.get(), std::exchange(self.pending_, nullptr));
        }
        struct ReturnBuffer {
            pw_stream *stream;
            pw_buffer *buffer;
            ~ReturnBuffer() {
                if (buffer)
                    pw_stream_queue_buffer(stream, buffer);
            }
        } loan{self.stream_.get(), latest};
        if (self.error_[0])
            return;
        const auto *buffer = latest->buffer;
        const auto &d = buffer->datas[0];
        if (buffer->n_datas < 1 || !d.chunk || d.chunk->stride <= 0 ||
            (static_cast<std::uint32_t>(d.chunk->flags) & SPA_CHUNK_FLAG_CORRUPTED)) {
            ++self.stats_.malformed;
            return;
        }
        auto width = self.format_.size.width, height = self.format_.size.height;
        std::uint32_t x = 0, y = 0;
        if (auto *crop = static_cast<spa_meta_region *>(
                spa_buffer_find_meta_data(buffer, SPA_META_VideoCrop, sizeof(spa_meta_region)));
            crop && spa_meta_region_is_valid(crop)) {
            const auto &region = crop->region;
            if (region.position.x < 0 || region.position.y < 0 ||
                std::uint64_t(region.position.x) + region.size.width > width ||
                std::uint64_t(region.position.y) + region.size.height > height) {
                ++self.stats_.malformed;
                return;
            }
            x = static_cast<std::uint32_t>(region.position.x);
            y = static_cast<std::uint32_t>(region.position.y);
            width = region.size.width;
            height = region.size.height;
        }
        const auto order = self.format_.format == SPA_VIDEO_FORMAT_BGRx ||
                                   self.format_.format == SPA_VIDEO_FORMAT_BGRA
                               ? PixelOrder::bgrx
                               : PixelOrder::rgbx;
        const auto pixels = self.gpu_
                                ? gpu_pixels(*buffer, self.format_, x, y, width, height, order)
                                : mapped_pixels(d, x, y, width, height, order);
        if (!pixels) {
            ++self.stats_.malformed;
            return;
        }
        const auto *header = static_cast<const spa_meta_header *>(
            spa_buffer_find_meta_data(buffer, SPA_META_Header, sizeof(spa_meta_header)));
        self.ready_ = CapturedFrame{
            *pixels, now_us(),
            header && header->pts > 0 ? static_cast<std::uint64_t>(header->pts) / 1000 : 0};
        self.pending_ = std::exchange(loan.buffer, nullptr);
        ++self.stats_.received;
        pw_thread_loop_signal(self.loop_.get(), false);
    }
    // The usual gap between frames. The median ignores pauses while nothing moves.
    std::uint64_t interval() const {
        const auto count = arrivals_.size();
        if (arrived_ < count)
            return 0;
        std::array<std::uint64_t, std::tuple_size_v<decltype(arrivals_)> - 1> gaps;
        for (std::size_t i = 0; i < gaps.size(); ++i)
            gaps[i] = arrivals_[(arrived_ + i + 1) % count] - arrivals_[(arrived_ + i) % count];
        std::nth_element(gaps.begin(), gaps.begin() + gaps.size() / 2, gaps.end());
        return gaps[gaps.size() / 2];
    }

    static const spa_pod *offer(spa_pod_builder &builder, unsigned fps,
                                std::span<const std::uint64_t> modifiers) {
        const spa_rectangle preferred{1920, 1080}, minimum{1, 1}, maximum{4096, 2160};
        const spa_fraction rate{fps, 1}, slow{0, 1}, fast{144, 1};
        spa_pod_frame object{};
        spa_pod_builder_push_object(&builder, &object, SPA_TYPE_OBJECT_Format,
                                    SPA_PARAM_EnumFormat);
        spa_pod_builder_add(
            &builder, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
            SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
            SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
                                   SPA_VIDEO_FORMAT_BGRA, SPA_VIDEO_FORMAT_RGBx,
                                   SPA_VIDEO_FORMAT_RGBA),
            SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&preferred, &minimum, &maximum),
            SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&rate, &slow, &fast), 0);
        if (!modifiers.empty()) {
            // The source picks the modifier, because it allocates the buffers.
            spa_pod_builder_prop(&builder, SPA_FORMAT_VIDEO_modifier,
                                 SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
            spa_pod_frame choice{};
            spa_pod_builder_push_choice(&builder, &choice, SPA_CHOICE_Enum, 0);
            // The first entry is the default; the alternatives follow it.
            spa_pod_builder_long(&builder, static_cast<std::int64_t>(modifiers[0]));
            for (const auto modifier : modifiers)
                spa_pod_builder_long(&builder, static_cast<std::int64_t>(modifier));
            spa_pod_builder_pop(&builder, &choice);
        }
        return static_cast<const spa_pod *>(spa_pod_builder_pop(&builder, &object));
    }

  public:
    PipeWireCapture(unsigned fps, std::span<const std::uint64_t> modifiers) {
        if (!loop_)
            throw std::runtime_error("cannot create PipeWire loop");
        context_ = open_capture_context(pw_thread_loop_get_loop(loop_.get()));
        if (!context_)
            throw std::runtime_error("cannot create PipeWire context");
        if (!local_node_)
            portal_.emplace();
        core_.reset(portal_
                        ? pw_context_connect_fd(context_.get(), portal_->open_remote(), nullptr, 0)
                        : pw_context_connect(context_.get(), nullptr, 0));
        if (!core_)
            throw std::runtime_error("cannot connect to portal PipeWire remote");
        auto *properties = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY,
                                             "Capture", PW_KEY_MEDIA_ROLE, "Screen",
                                             // If the screen goes away, report an error. Never
                                             // wait for, or show, another video source.
                                             PW_KEY_NODE_DONT_RECONNECT, "true", nullptr);
        if (!properties)
            throw std::runtime_error("cannot allocate PipeWire properties");
        const auto serial = portal_ ? portal_->serial() : std::string();
        if (!serial.empty())
            pw_properties_set(properties, PW_KEY_TARGET_OBJECT, serial.c_str());
        stream_.reset(pw_stream_new(core_.get(), "Cloudy screen capture", properties));
        if (!stream_)
            throw std::runtime_error("cannot create PipeWire stream");
        static const pw_stream_events events = [] {
            pw_stream_events result{};
            result.version = PW_VERSION_STREAM_EVENTS;
            result.state_changed = state;
            result.param_changed = parameter;
            result.add_buffer = added;
            result.remove_buffer = removed;
            result.process = process;
            return result;
        }();
        pw_stream_add_listener(stream_.get(), &listener_.hook, &events, this);
        listener_.attached = true;
        std::array<std::byte, 4096> storage{};
        spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage.data(), storage.size());
        // In order of preference: GPU buffers, then shared memory.
        std::array<const spa_pod *, 2> formats{};
        std::uint32_t count = 0;
        if (!modifiers.empty())
            formats[count++] = offer(builder, fps, modifiers);
        formats[count++] = offer(builder, fps, {});
        if (!formats[0] || !formats[count - 1])
            throw std::runtime_error("too many capture formats");
        const auto flags =
            static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS);
        if (pw_stream_connect(stream_.get(), PW_DIRECTION_INPUT,
                              !portal_         ? number(local_node_, 1, 0x7fffffff)
                              : serial.empty() ? portal_->node()
                                               : PW_ID_ANY,
                              flags, formats.data(), count) < 0)
            throw std::runtime_error("cannot connect screen stream");
        if (pw_thread_loop_start(loop_.get()) < 0)
            throw std::runtime_error("cannot start the PipeWire thread");
    }
    ~PipeWireCapture() override {
        release();
        pw_thread_loop_stop(loop_.get()); // Members can then be destroyed without the lock.
    }
    void release() override {
        if (!reader_.owns_lock())
            return;
        reader_.unlock(); // First, because removed() may hold the loop lock and wait for this.
        const LoopLock lock(loop_.get());
        if (loan_)
            pw_stream_queue_buffer(stream_.get(), std::exchange(loan_, nullptr));
    }
    std::optional<CapturedFrame> next(std::chrono::milliseconds timeout) override {
        if (timeout.count() < 0 || timeout > std::chrono::seconds(5))
            throw std::invalid_argument("capture timeout must be 0 through 5000 ms");
        release();
        const auto until = Clock::now() + timeout;
        while (true) {
            if (portal_ && portal_->closed())
                throw std::runtime_error("screen sharing session closed");
            const LoopLock lock(loop_.get());
            if (error_[0])
                throw std::runtime_error(error_.data());
            if (!ready_) {
                const auto remaining = std::chrono::nanoseconds(until - Clock::now()).count();
                if (remaining <= 0)
                    return {};
                timespec wake{};
                pw_thread_loop_get_time(loop_.get(), &wake,
                                        std::min<std::int64_t>(remaining, 10000000));
                pw_thread_loop_timed_wait_full(loop_.get(), &wake);
            }
            if (ready_ && !error_[0]) {
                reader_.lock();
                loan_ = std::exchange(pending_, nullptr);
                auto frame = *std::exchange(ready_, std::nullopt);
                frame.interval_us = interval();
                return frame;
            }
        }
    }
    CaptureStats statistics() const override {
        const LoopLock lock(loop_.get());
        return stats_;
    }
};
} // namespace
std::unique_ptr<ScreenCapture> open_screen_capture(unsigned fps,
                                                   std::span<const std::uint64_t> modifiers) {
    return std::make_unique<PipeWireCapture>(fps, modifiers);
}
std::string_view capture_prompt() {
    return "Select a screen in the desktop portal.";
}
} // namespace cloudy
