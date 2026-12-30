// Plays the compositor's part for capture tests: a 1920x1080 PipeWire video source
// that draws at a fixed rate and counts the frames it had no free buffer for. With a
// second size, it alternates between both, as when the user changes the resolution.
#include "common/runtime.hpp"
#include "media/pixels.hpp"
#include <algorithm>
#include <cstdio>
#include <iostream>
#include <memory>
#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <stdexcept>
namespace {
struct Source {
    pw_main_loop *loop = nullptr;
    pw_stream *stream = nullptr;
    std::uint32_t fps = 0;
    cloudy::Dimensions sizes[2]{{1920, 1080}, {1920, 1080}};
    cloudy::Dimensions size{}; // Negotiated, unlike the one wanted next.
    std::uint64_t drawn = 0, lost = 0, frame = 0, changes = 0;
    bool announced = false;
};
const spa_pod *offer(spa_pod_builder &builder, cloudy::Dimensions wanted, std::uint32_t fps) {
    const spa_rectangle size{wanted.width, wanted.height};
    const spa_fraction variable{0, 1}, rate{fps, 1};
    return static_cast<const spa_pod *>(spa_pod_builder_add_object(
        &builder, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType,
        SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
        SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
        SPA_POD_Id(SPA_VIDEO_FORMAT_BGRx), SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&size),
        SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&rate, &variable, &rate)));
}
void parameter(void *data, std::uint32_t id, const spa_pod *param) {
    if (id != SPA_PARAM_Format || !param)
        return;
    auto &self = *static_cast<Source *>(data);
    spa_video_info_raw format{};
    if (spa_format_video_raw_parse(param, &format) < 0)
        return;
    self.size = {format.size.width, format.size.height};
    const auto stride = self.size.width * 4;
    std::array<std::byte, 1024> storage{};
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage.data(), storage.size());
    const spa_pod *params[2]{
        static_cast<spa_pod *>(spa_pod_builder_add_object(
            &builder, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers,
            SPA_POD_CHOICE_RANGE_Int(4, 2, 8), SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
            SPA_PARAM_BUFFERS_size, SPA_POD_Int(static_cast<int>(stride * self.size.height)),
            SPA_PARAM_BUFFERS_stride, SPA_POD_Int(static_cast<int>(stride)),
            SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_MemFd))),
        static_cast<spa_pod *>(
            spa_pod_builder_add_object(&builder, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta,
                                       SPA_PARAM_META_type, SPA_POD_Id(SPA_META_Header),
                                       SPA_PARAM_META_size, SPA_POD_Int(sizeof(spa_meta_header))))};
    pw_stream_update_params(self.stream, params, 2);
}
void resize(void *data, std::uint64_t) {
    auto &self = *static_cast<Source *>(data);
    std::array<std::byte, 1024> storage{};
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage.data(), storage.size());
    const auto *format = offer(builder, self.sizes[++self.changes % 2], self.fps);
    pw_stream_update_params(self.stream, &format, 1);
}
void draw(void *data, std::uint64_t) {
    auto &self = *static_cast<Source *>(data);
    if (!self.announced && pw_stream_get_node_id(self.stream) != SPA_ID_INVALID) {
        std::cout << "Node: " << pw_stream_get_node_id(self.stream) << '\n' << std::flush;
        self.announced = true;
    }
    if (pw_stream_get_state(self.stream, nullptr) != PW_STREAM_STATE_STREAMING)
        return;
    ++self.frame;
    auto *buffer = pw_stream_dequeue_buffer(self.stream);
    if (!buffer) {
        ++self.lost;
        return;
    }
    const auto [width, height] = self.size;
    const auto stride = width * 4;
    auto &d = buffer->buffer->datas[0];
    if (!d.data)
        throw std::runtime_error("unmapped source buffer");
    // A moving bar over a plain background, like scrolling a window.
    auto *pixels = static_cast<std::uint32_t *>(d.data);
    std::fill_n(pixels, width * height, 0xff303840U);
    for (std::uint64_t y = 0; y < 60; ++y)
        std::fill_n(pixels + (self.frame * 12 % (height - 60) + y) * width, width, 0xffe0a020U);
    d.chunk->offset = 0;
    d.chunk->size = stride * height;
    d.chunk->stride = static_cast<int>(stride);
    d.chunk->flags = 0;
    if (auto *header = static_cast<spa_meta_header *>(
            spa_buffer_find_meta_data(buffer->buffer, SPA_META_Header, sizeof(spa_meta_header)))) {
        header->pts = static_cast<std::int64_t>(cloudy::now_us() * 1000);
        header->flags = 0;
        header->seq = self.frame;
    }
    pw_stream_queue_buffer(self.stream, buffer);
    pw_stream_trigger_process(self.stream);
    ++self.drawn;
}
void stop(void *data, std::uint64_t) {
    pw_main_loop_quit(static_cast<Source *>(data)->loop);
}
} // namespace
int main(int argc, char **argv) {
    if (argc != 3 && argc != 6) {
        std::cerr << "Usage: pipewire-source FPS SECONDS [WIDTH HEIGHT CHANGE_EVERY_MS]\n";
        return 1;
    }
    const auto fps = cloudy::number(argv[1], 1, 240), seconds = cloudy::number(argv[2], 1, 600);
    pw_init(nullptr, nullptr);
    Source source;
    source.fps = fps;
    if (argc == 6)
        source.sizes[1] = {cloudy::number(argv[3], 64, 4096), cloudy::number(argv[4], 64, 2160)};
    source.loop = pw_main_loop_new(nullptr);
    if (!source.loop)
        return 1;
    auto *loop = pw_main_loop_get_loop(source.loop);
    pw_stream_events events{};
    events.version = PW_VERSION_STREAM_EVENTS;
    events.param_changed = parameter;
    source.stream =
        pw_stream_new_simple(loop, "cloudy-test-source",
                             pw_properties_new(PW_KEY_MEDIA_CLASS, "Video/Source", PW_KEY_NODE_NAME,
                                               "cloudy-test-source", nullptr),
                             &events, &source);
    if (!source.stream)
        return 1;
    std::array<std::byte, 1024> storage{};
    spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage.data(), storage.size());
    const auto *format = offer(builder, source.sizes[0], fps);
    if (pw_stream_connect(
            source.stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
            static_cast<pw_stream_flags>(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS),
            &format, 1) < 0)
        return 1;
    const auto interval = 1000000000L / static_cast<long>(fps);
    timespec first{0, interval}, every{0, interval}, end{static_cast<time_t>(seconds), 0};
    pw_loop_update_timer(loop, pw_loop_add_timer(loop, draw, &source), &first, &every, false);
    pw_loop_update_timer(loop, pw_loop_add_timer(loop, stop, &source), &end, nullptr, false);
    if (argc == 6) {
        const auto ms = cloudy::number(argv[5], 20, 60000);
        timespec change{ms / 1000, static_cast<long>(ms % 1000) * 1000000};
        pw_loop_update_timer(loop, pw_loop_add_timer(loop, resize, &source), &change, &change,
                             false);
    }
    pw_main_loop_run(source.loop);
    std::cout << "Drawn: " << source.drawn << " No free buffer: " << source.lost
              << " Size changes: " << source.changes << '\n';
    pw_stream_destroy(source.stream);
    pw_main_loop_destroy(source.loop);
    pw_deinit();
}
