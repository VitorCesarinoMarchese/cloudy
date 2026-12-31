#include "capture/sound.hpp"
#include "capture/voice_apps.hpp"
#include "common/runtime.hpp"
#include "platform/pipewire_sound.hpp"
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
namespace cloudy {
namespace {
std::string_view property(const spa_dict *properties, const char *key) {
    const auto *value = properties ? spa_dict_lookup(properties, key) : nullptr;
    return value ? value : "";
}
// Records from the apps themselves rather than from the speakers, because only there can the
// voice chat still be left out. PipeWire mixes everything that is linked to one input.
class PipeWireSoundCapture final : public SoundCapture {
    // An app that plays sound. PipeWire tells its name only to those who ask.
    struct App {
        PipeWireSoundCapture *owner;
        std::uint32_t id;
        pw_proxy *proxy;
        spa_hook hook{};
        bool shared = false;
        App(PipeWireSoundCapture *capture, std::uint32_t node, pw_proxy *bound)
            : owner(capture), id(node), proxy(bound) {}
        App(const App &) = delete;
        App &operator=(const App &) = delete;
        ~App() {
            spa_hook_remove(&hook);
            pw_proxy_destroy(proxy);
        }
    };
    struct Port {
        std::uint32_t node;
        std::string channel;
        bool output;
    };
    struct Link {
        pw_proxy *proxy;
        explicit Link(pw_proxy *p) : proxy(p) {}
        Link(const Link &) = delete;
        Link &operator=(const Link &) = delete;
        ~Link() {
            if (proxy)
                pw_proxy_destroy(proxy);
        }
    };
    struct RegistryDelete {
        void operator()(pw_registry *registry) const {
            pw_proxy_destroy(reinterpret_cast<pw_proxy *>(registry));
        }
    };
    PipeWireRuntime runtime_;
    SoundReady ready_;
    std::array<float, sound_block> block_{};
    std::size_t filled_ = 0;
    std::uint64_t arrived_us_ = 0;
    std::unique_ptr<pw_thread_loop, PipeWireDelete> loop_{
        pw_thread_loop_new("cloudy-sound", nullptr)};
    std::unique_ptr<pw_context, PipeWireDelete> context_;
    std::unique_ptr<pw_core, PipeWireDelete> core_;
    std::unique_ptr<pw_registry, RegistryDelete> registry_;
    PipeWireListener registry_listener_;
    std::unique_ptr<pw_stream, PipeWireDelete> stream_;
    PipeWireListener stream_listener_;
    std::map<std::uint32_t, App> apps_;
    std::map<std::uint32_t, Port> ports_;
    std::map<std::pair<std::uint32_t, std::uint32_t>, Link> links_; // By output and input port.

    static bool goes_to(std::string_view from, std::string_view to) {
        // Everything on neither side, such as a center speaker, goes to both.
        const auto side = [](std::string_view channel) {
            return channel.ends_with('L') || channel == "FLC"   ? 'L'
                   : channel.ends_with('R') || channel == "FRC" ? 'R'
                                                                : ' ';
        };
        return from != "LFE" && (side(from) == ' ' || side(from) == side(to));
    }
    void link() {
        const auto own = pw_stream_get_node_id(stream_.get());
        for (const auto &[from, output] : ports_) {
            const auto app = apps_.find(output.node);
            if (!output.output || app == apps_.end() || !app->second.shared)
                continue;
            for (const auto &[to, input] : ports_) {
                if (input.output || input.node != own || links_.contains({from, to}) ||
                    !goes_to(output.channel, input.channel))
                    continue;
                // Passive, so that an app which stopped playing can still go to sleep.
                auto *properties = pw_properties_new(PW_KEY_LINK_PASSIVE, "true", nullptr);
                pw_properties_setf(properties, PW_KEY_LINK_OUTPUT_NODE, "%u", output.node);
                pw_properties_setf(properties, PW_KEY_LINK_OUTPUT_PORT, "%u", from);
                pw_properties_setf(properties, PW_KEY_LINK_INPUT_NODE, "%u", own);
                pw_properties_setf(properties, PW_KEY_LINK_INPUT_PORT, "%u", to);
                links_.try_emplace({from, to},
                                   static_cast<pw_proxy *>(pw_core_create_object(
                                       core_.get(), "link-factory", PW_TYPE_INTERFACE_Link,
                                       PW_VERSION_LINK, &properties->dict, 0)));
                pw_properties_free(properties);
            }
        }
    }
    static void described(void *data, const pw_node_info *info) {
        auto &app = *static_cast<App *>(data);
        if (!info->props || !(info->change_mask & PW_NODE_CHANGE_MASK_PROPS))
            return;
        app.shared = property(info->props, PW_KEY_NODE_NAME) != sound_output_name &&
                     // Loopbacks and effects would repeat what the apps already play.
                     property(info->props, PW_KEY_NODE_LINK_GROUP).empty();
        for (const auto *key : {PW_KEY_APP_PROCESS_BINARY, PW_KEY_APP_ID, PW_KEY_APP_NAME,
                                PW_KEY_NODE_NAME, "pipewire.access.portal.app_id"})
            if (is_voice_app(property(info->props, key)))
                app.shared = false;
        app.owner->link();
    }
    static void added(void *data, std::uint32_t id, std::uint32_t, const char *type, std::uint32_t,
                      const spa_dict *properties) {
        auto &self = *static_cast<PipeWireSoundCapture *>(data);
        if (!std::strcmp(type, PW_TYPE_INTERFACE_Port)) {
            const auto node = property(properties, PW_KEY_NODE_ID);
            if (node.empty())
                return;
            self.ports_.insert_or_assign(
                id, Port{number(node, 0, SPA_ID_INVALID),
                         std::string(property(properties, PW_KEY_AUDIO_CHANNEL)),
                         property(properties, PW_KEY_PORT_DIRECTION) == "out" &&
                             property(properties, PW_KEY_PORT_MONITOR) != "true"});
            self.link();
        } else if (!std::strcmp(type, PW_TYPE_INTERFACE_Node) &&
                   property(properties, PW_KEY_MEDIA_CLASS) == "Stream/Output/Audio") {
            auto *proxy = static_cast<pw_proxy *>(
                pw_registry_bind(self.registry_.get(), id, type, PW_VERSION_NODE, 0));
            if (!proxy)
                return;
            static const pw_node_events events = [] {
                pw_node_events result{};
                result.version = PW_VERSION_NODE_EVENTS;
                result.info = described;
                return result;
            }();
            auto &app = self.apps_.try_emplace(id, &self, id, proxy).first->second;
            pw_node_add_listener(reinterpret_cast<pw_node *>(proxy), &app.hook, &events, &app);
        }
    }
    static void removed(void *data, std::uint32_t id) {
        auto &self = *static_cast<PipeWireSoundCapture *>(data);
        self.apps_.erase(id);
        if (self.ports_.erase(id))
            std::erase_if(self.links_, [&](const auto &link) {
                return link.first.first == id || link.first.second == id;
            });
    }
    static void state(void *data, pw_stream_state, pw_stream_state, const char *) {
        // The stream learns its own number after others may have announced its ports.
        auto &self = *static_cast<PipeWireSoundCapture *>(data);
        if (self.stream_)
            self.link();
    }
    static void process(void *data) {
        auto &self = *static_cast<PipeWireSoundCapture *>(data);
        while (auto *buffer = pw_stream_dequeue_buffer(self.stream_.get())) {
            const auto &d = buffer->buffer->datas[0];
            if (d.data && d.chunk && d.chunk->offset <= d.maxsize &&
                d.chunk->size <= d.maxsize - d.chunk->offset)
                self.take(std::span(reinterpret_cast<const float *>(
                                        static_cast<const std::byte *>(d.data) + d.chunk->offset),
                                    d.chunk->size / sizeof(float)));
            pw_stream_queue_buffer(self.stream_.get(), buffer);
        }
    }
    void take(std::span<const float> samples) {
        const auto now = now_us();
        if (now - arrived_us_ > 200000)
            filled_ = 0; // The rest from before a pause.
        arrived_us_ = now;
        while (!samples.empty()) {
            const auto count = std::min(samples.size(), block_.size() - filled_);
            std::ranges::copy(samples.first(count),
                              block_.begin() + static_cast<std::ptrdiff_t>(filled_));
            samples = samples.subspan(count);
            filled_ += count;
            if (filled_ == block_.size()) {
                filled_ = 0;
                ready_(block_);
            }
        }
    }

  public:
    explicit PipeWireSoundCapture(SoundReady ready) : ready_(std::move(ready)) {
        if (!loop_)
            throw std::runtime_error("cannot create PipeWire loop");
        context_ = open_pipewire_context(pw_thread_loop_get_loop(loop_.get()));
        if (!context_)
            throw std::runtime_error("cannot create PipeWire context");
        core_.reset(pw_context_connect(context_.get(), nullptr, 0));
        if (!core_)
            throw std::runtime_error("cannot connect to PipeWire");
        stream_.reset(pw_stream_new(
            core_.get(), "Cloudy sound capture",
            pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
                              PW_KEY_NODE_NAME, "cloudy-host",
                              // Otherwise the desktop would link it to the microphone.
                              PW_KEY_NODE_AUTOCONNECT, "false", nullptr)));
        if (!stream_)
            throw std::runtime_error("cannot create PipeWire stream");
        static const pw_stream_events stream_events = [] {
            pw_stream_events result{};
            result.version = PW_VERSION_STREAM_EVENTS;
            result.state_changed = state;
            result.process = process;
            return result;
        }();
        pw_stream_add_listener(stream_.get(), &stream_listener_.hook, &stream_events, this);
        stream_listener_.attached = true;
        connect_sound(stream_.get(), PW_DIRECTION_INPUT, PW_STREAM_FLAG_MAP_BUFFERS);
        registry_.reset(pw_core_get_registry(core_.get(), PW_VERSION_REGISTRY, 0));
        if (!registry_)
            throw std::runtime_error("cannot list PipeWire apps");
        static const pw_registry_events registry_events = [] {
            pw_registry_events result{};
            result.version = PW_VERSION_REGISTRY_EVENTS;
            result.global = added;
            result.global_remove = removed;
            return result;
        }();
        pw_registry_add_listener(registry_.get(), &registry_listener_.hook, &registry_events, this);
        registry_listener_.attached = true;
        if (pw_thread_loop_start(loop_.get()) < 0)
            throw std::runtime_error("cannot start the PipeWire thread");
    }
    ~PipeWireSoundCapture() override {
        pw_thread_loop_stop(loop_.get()); // Members can then be destroyed without the lock.
    }
};
} // namespace
std::unique_ptr<SoundCapture> open_sound_capture(SoundReady ready) {
    return std::make_unique<PipeWireSoundCapture>(std::move(ready));
}
} // namespace cloudy
