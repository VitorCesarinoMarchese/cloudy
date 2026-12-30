#include "render/window.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
namespace cloudy {
namespace {
void check(bool success) {
    if (!success)
        throw std::runtime_error(std::string("SDL: ") + SDL_GetError());
}
// BT601_LIMITED with the BT.709 primaries that sRGB screens use, as SDL's own JPEG
// constant has. SDL 3.2 cannot convert YUV with BT.601 primaries and draws black.
constexpr auto screen_colorspace = SDL_DEFINE_COLORSPACE(
    SDL_COLOR_TYPE_YCBCR, SDL_COLOR_RANGE_LIMITED, SDL_CHROMA_LOCATION_LEFT,
    SDL_COLOR_PRIMARIES_BT709, SDL_TRANSFER_CHARACTERISTICS_BT601, SDL_MATRIX_COEFFICIENTS_BT601);
struct Video {
    Video() {
        check(SDL_InitSubSystem(SDL_INIT_VIDEO));
    }
    ~Video() {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
};
struct WindowDelete {
    void operator()(SDL_Window *window) const {
        SDL_DestroyWindow(window);
    }
};
struct RendererDelete {
    void operator()(SDL_Renderer *renderer) const {
        SDL_DestroyRenderer(renderer);
    }
};
struct TextureDelete {
    void operator()(SDL_Texture *texture) const {
        SDL_DestroyTexture(texture);
    }
};
} // namespace
struct VideoWindow::Impl {
    Video video;
    std::unique_ptr<SDL_Window, WindowDelete> window;
    std::unique_ptr<SDL_Renderer, RendererDelete> renderer;
    std::unique_ptr<SDL_Texture, TextureDelete> frame;
    SDL_PixelFormat format = SDL_PIXELFORMAT_UNKNOWN;
    bool open = true;

    Impl()
        : window(SDL_CreateWindow("Cloudy live preview", 960, 540,
                                  SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY)) {
        check(window != nullptr);
        renderer.reset(SDL_CreateRenderer(window.get(), nullptr));
        check(renderer != nullptr);
        redraw();
    }
    // Keeps one texture and replaces it only when the picture's shape changes.
    void prepare(SDL_PixelFormat wanted, int width, int height) {
        if (frame && format == wanted && frame->w == width && frame->h == height)
            return;
        const auto properties = SDL_CreateProperties();
        check(properties != 0);
        SDL_SetNumberProperty(properties, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, wanted);
        SDL_SetNumberProperty(properties, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER,
                              SDL_TEXTUREACCESS_STREAMING);
        SDL_SetNumberProperty(properties, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, width);
        SDL_SetNumberProperty(properties, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, height);
        if (wanted != SDL_PIXELFORMAT_RGB24)
            SDL_SetNumberProperty(properties, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER,
                                  screen_colorspace);
        frame.reset(SDL_CreateTextureWithProperties(renderer.get(), properties));
        SDL_DestroyProperties(properties);
        check(frame != nullptr);
        // Raw previews keep exact pixels. Video is usually scaled down to fit.
        check(SDL_SetTextureScaleMode(frame.get(), wanted == SDL_PIXELFORMAT_RGB24
                                                       ? SDL_SCALEMODE_NEAREST
                                                       : SDL_SCALEMODE_LINEAR));
        format = wanted;
    }
    void redraw() {
        check(SDL_SetRenderDrawColor(renderer.get(), 0, 0, 0, SDL_ALPHA_OPAQUE));
        check(SDL_RenderClear(renderer.get()));
        int width = 0, height = 0;
        check(SDL_GetRenderOutputSize(renderer.get(), &width, &height));
        if (frame && width > 0 && height > 0) {
            const float scale = std::min(static_cast<float>(width) / static_cast<float>(frame->w),
                                         static_cast<float>(height) / static_cast<float>(frame->h));
            const float w = std::max(1.0F, std::floor(static_cast<float>(frame->w) * scale));
            const float h = std::max(1.0F, std::floor(static_cast<float>(frame->h) * scale));
            const SDL_FRect destination{std::floor((static_cast<float>(width) - w) / 2),
                                        std::floor((static_cast<float>(height) - h) / 2), w, h};
            check(SDL_RenderTexture(renderer.get(), frame.get(), nullptr, &destination));
        }
        check(SDL_RenderPresent(renderer.get()));
    }
};
VideoWindow::VideoWindow() : impl_(std::make_unique<Impl>()) {}
VideoWindow::~VideoWindow() = default;
bool VideoWindow::poll() {
    SDL_Event event;
    bool redraw = false;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT ||
            (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
             event.window.windowID == SDL_GetWindowID(impl_->window.get())) ||
            (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_ESCAPE &&
             event.key.windowID == SDL_GetWindowID(impl_->window.get())))
            impl_->open = false;
        if (event.type == SDL_EVENT_WINDOW_EXPOSED ||
            event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
            redraw = true;
    }
    if (redraw && impl_->open)
        impl_->redraw();
    return impl_->open;
}
void VideoWindow::present(RawFrameView frame) {
    if (!frame.width || !frame.height || frame.width > 4096 || frame.height > 2160 ||
        frame.pixels.size() != std::uint64_t(frame.width) * frame.height * 3)
        throw std::invalid_argument("invalid RGB frame for display");
    impl_->prepare(SDL_PIXELFORMAT_RGB24, static_cast<int>(frame.width),
                   static_cast<int>(frame.height));
    check(SDL_UpdateTexture(impl_->frame.get(), nullptr, frame.pixels.data(),
                            static_cast<int>(frame.width * 3)));
    impl_->redraw();
}
void VideoWindow::present(const VideoFrame &frame) {
    const bool nv12 = frame.layout == PlaneLayout::nv12;
    if (!frame.width || !frame.height || frame.width > 4096 || frame.height > 2160 ||
        !frame.planes[0] || !frame.planes[1] || (!nv12 && !frame.planes[2]))
        throw std::invalid_argument("invalid video frame for display");
    impl_->prepare(nv12 ? SDL_PIXELFORMAT_NV12 : SDL_PIXELFORMAT_IYUV,
                   static_cast<int>(frame.width), static_cast<int>(frame.height));
    auto *texture = impl_->frame.get();
    if (nv12)
        check(SDL_UpdateNVTexture(texture, nullptr, frame.planes[0], frame.strides[0],
                                  frame.planes[1], frame.strides[1]));
    else
        check(SDL_UpdateYUVTexture(texture, nullptr, frame.planes[0], frame.strides[0],
                                   frame.planes[1], frame.strides[1], frame.planes[2],
                                   frame.strides[2]));
    impl_->redraw();
}
std::string_view VideoWindow::renderer() const {
    const char *name = SDL_GetRendererName(impl_->renderer.get());
    return name ? name : "unknown renderer";
}
} // namespace cloudy
