#include "platform/pipewire_sound.hpp"
#include "render/sound_output.hpp"
#include <algorithm>
#include <utility>
namespace cloudy {
namespace {
class PipeWireSoundOutput final : public SoundOutput {
    PipeWireRuntime runtime_;
    std::function<void(std::span<float>)> fill_;
    std::unique_ptr<pw_thread_loop, PipeWireDelete> loop_{
        pw_thread_loop_new("cloudy-sound", nullptr)};
    std::unique_ptr<pw_context, PipeWireDelete> context_;
    std::unique_ptr<pw_core, PipeWireDelete> core_;
    std::unique_ptr<pw_stream, PipeWireDelete> stream_;
    PipeWireListener listener_;
    static void process(void *data) {
        auto &self = *static_cast<PipeWireSoundOutput *>(data);
        auto *buffer = pw_stream_dequeue_buffer(self.stream_.get());
        if (!buffer)
            return;
        auto &d = buffer->buffer->datas[0];
        constexpr auto stride = sizeof(float) * sound_channels;
        const auto room = d.data ? d.maxsize / stride : 0;
        const auto frames =
            buffer->requested ? std::min<std::uint64_t>(buffer->requested, room) : room;
        self.fill_({static_cast<float *>(d.data), frames * sound_channels});
        d.chunk->offset = 0;
        d.chunk->stride = static_cast<std::int32_t>(stride);
        d.chunk->size = static_cast<std::uint32_t>(frames * stride);
        pw_stream_queue_buffer(self.stream_.get(), buffer);
    }

  public:
    explicit PipeWireSoundOutput(std::function<void(std::span<float>)> fill)
        : fill_(std::move(fill)) {
        if (!loop_)
            throw std::runtime_error("cannot create PipeWire loop");
        context_ = open_pipewire_context(pw_thread_loop_get_loop(loop_.get()));
        if (!context_)
            throw std::runtime_error("cannot create PipeWire context");
        core_.reset(pw_context_connect(context_.get(), nullptr, 0));
        if (!core_)
            throw std::runtime_error("cannot connect to PipeWire");
        stream_.reset(pw_stream_new(
            core_.get(), "Shared screen",
            pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
                              PW_KEY_MEDIA_ROLE, "Movie", PW_KEY_NODE_NAME, sound_output_name,
                              // Shorter turns than usual, to stay close to the picture.
                              PW_KEY_NODE_LATENCY, "480/48000", PW_KEY_APP_NAME, "Cloudy",
                              PW_KEY_NODE_DESCRIPTION, "Cloudy", nullptr)));
        if (!stream_)
            throw std::runtime_error("cannot create PipeWire stream");
        static const pw_stream_events events = [] {
            pw_stream_events result{};
            result.version = PW_VERSION_STREAM_EVENTS;
            result.process = process;
            return result;
        }();
        pw_stream_add_listener(stream_.get(), &listener_.hook, &events, this);
        listener_.attached = true;
        connect_sound(
            stream_.get(), PW_DIRECTION_OUTPUT,
            static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS));
        if (pw_thread_loop_start(loop_.get()) < 0)
            throw std::runtime_error("cannot start the PipeWire thread");
    }
    ~PipeWireSoundOutput() override {
        pw_thread_loop_stop(loop_.get()); // Members can then be destroyed without the lock.
    }
};
} // namespace
std::unique_ptr<SoundOutput> open_sound_output(std::function<void(std::span<float>)> fill) {
    return std::make_unique<PipeWireSoundOutput>(std::move(fill));
}
} // namespace cloudy
