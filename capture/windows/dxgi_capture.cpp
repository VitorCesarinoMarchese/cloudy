#include "capture/capture.hpp"
#include "capture/pointer.hpp"
#include "common/runtime.hpp"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdexcept>
#include <string>
#include <wrl/client.h>
namespace cloudy {
namespace {
using Microsoft::WRL::ComPtr;
[[noreturn]] void fail(const char *operation, HRESULT result) {
    char code[16]{};
    std::snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(result));
    throw std::runtime_error(std::string(operation) + " failed: " + code);
}
void check(HRESULT result, const char *operation) {
    if (FAILED(result))
        fail(operation, result);
}
// Desktop Duplication of the primary monitor. Each picture is copied once, from the
// GPU to a texture that the CPU can read, which stays mapped while it is lent out. Windows
// delivers the mouse pointer apart from the picture, so it is drawn into that texture.
class DxgiCapture final : public ScreenCapture {
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGIOutput1> output_;
    ComPtr<IDXGIOutputDuplication> duplication_;
    ComPtr<ID3D11Texture2D> readable_;
    D3D11_TEXTURE2D_DESC readable_description_{};
    bool mapped_ = false;
    PointerShape pointer_;
    PointerPainter painter_;
    POINT pointer_position_{};
    bool pointer_visible_ = false;
    CaptureStats stats_;
    static ComPtr<IDXGIAdapter1> find_primary(ComPtr<IDXGIOutput1> &output) {
        ComPtr<IDXGIFactory1> factory;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i = 0; SUCCEEDED(factory->EnumAdapters1(i, &adapter)); ++i) {
            ComPtr<IDXGIOutput> candidate;
            for (UINT j = 0; SUCCEEDED(adapter->EnumOutputs(j, &candidate)); ++j) {
                DXGI_OUTPUT_DESC description{};
                check(candidate->GetDesc(&description), "IDXGIOutput::GetDesc");
                const auto &area = description.DesktopCoordinates;
                // Windows places the primary monitor at the origin.
                if (description.AttachedToDesktop && !area.left && !area.top) {
                    check(candidate.As(&output), "IDXGIOutput1");
                    return adapter;
                }
            }
        }
        throw std::runtime_error("no monitor is attached to this desktop");
    }
    // False while Windows is switching desktops or display modes.
    bool duplicate() {
        duplication_.Reset();
        const auto result = output_->DuplicateOutput(device_.Get(), &duplication_);
        if (result == E_ACCESSDENIED || result == DXGI_ERROR_ACCESS_LOST ||
            result == DXGI_ERROR_SESSION_DISCONNECTED)
            return false;
        if (result == DXGI_ERROR_UNSUPPORTED)
            throw std::runtime_error("this display does not support Desktop Duplication");
        check(result, "DuplicateOutput");
        DXGI_OUTDUPL_DESC description{};
        duplication_->GetDesc(&description);
        if (description.Rotation != DXGI_MODE_ROTATION_IDENTITY &&
            description.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED)
            throw std::runtime_error("rotated monitors are not supported");
        return true;
    }
    void copy(ID3D11Texture2D &picture) {
        D3D11_TEXTURE2D_DESC description{};
        picture.GetDesc(&description);
        if (description.Format != DXGI_FORMAT_B8G8R8A8_UNORM || description.Width > 4096 ||
            description.Height > 4096)
            throw std::runtime_error("unsupported screen format; requires 8-bit BGRA, at most "
                                     "4096x4096");
        if (!readable_ || readable_description_.Width != description.Width ||
            readable_description_.Height != description.Height) {
            D3D11_TEXTURE2D_DESC wanted{};
            wanted.Width = description.Width;
            wanted.Height = description.Height;
            wanted.MipLevels = 1;
            wanted.ArraySize = 1;
            wanted.Format = description.Format;
            wanted.SampleDesc.Count = 1;
            wanted.Usage = D3D11_USAGE_STAGING;
            wanted.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
            readable_.Reset();
            check(device_->CreateTexture2D(&wanted, nullptr, &readable_), "CreateTexture2D");
            readable_description_ = wanted;
        }
        painter_.forget();
        context_->CopyResource(readable_.Get(), &picture);
    }

    // True if the pointer looks different from before.
    bool update_pointer(const DXGI_OUTDUPL_FRAME_INFO &info) {
        if (!info.LastMouseUpdateTime.QuadPart)
            return false;
        const bool was_visible = pointer_visible_;
        pointer_visible_ = info.PointerPosition.Visible;
        pointer_position_ = info.PointerPosition.Position;
        if (info.PointerShapeBufferSize) {
            pointer_.bytes.resize(info.PointerShapeBufferSize);
            DXGI_OUTDUPL_POINTER_SHAPE_INFO shape{};
            UINT size = 0;
            check(duplication_->GetFramePointerShape(info.PointerShapeBufferSize,
                                                     pointer_.bytes.data(), &size, &shape),
                  "GetFramePointerShape");
            const bool mono = shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
            pointer_.kind = mono ? PointerKind::mono
                            : shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR
                                ? PointerKind::masked
                                : PointerKind::blended;
            pointer_.width = shape.Width;
            pointer_.height = mono ? shape.Height / 2 : shape.Height;
            pointer_.stride = shape.Pitch;
        }
        return was_visible || pointer_visible_;
    }

  public:
    DxgiCapture() {
        const auto adapter = find_primary(output_);
        check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                &device_, nullptr, &context_),
              "D3D11CreateDevice");
        if (!duplicate())
            throw std::runtime_error("Windows denied access to the desktop");
    }
    ~DxgiCapture() override {
        release();
    }
    void release() override {
        if (mapped_)
            context_->Unmap(readable_.Get(), 0);
        mapped_ = false;
    }
    std::optional<CapturedFrame> next(std::chrono::milliseconds timeout) override {
        if (timeout.count() < 0 || timeout > std::chrono::seconds(5))
            throw std::invalid_argument("capture timeout must be 0 through 5000 ms");
        release();
        const auto until = Clock::now() + timeout;
        while (true) {
            const auto remaining =
                std::max(std::chrono::milliseconds(0),
                         std::chrono::ceil<std::chrono::milliseconds>(until - Clock::now()));
            if (!duplication_ && !duplicate()) {
                if (!remaining.count())
                    return {};
                Sleep(static_cast<DWORD>(std::min<std::int64_t>(remaining.count(), 20)));
                continue;
            }
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> resource;
            const auto result = duplication_->AcquireNextFrame(static_cast<UINT>(remaining.count()),
                                                               &info, &resource);
            if (result == DXGI_ERROR_WAIT_TIMEOUT)
                return {};
            if (result == DXGI_ERROR_ACCESS_LOST) {
                duplication_.Reset(); // A mode change, or a switch to the secure desktop.
                continue;
            }
            check(result, "AcquireNextFrame");
            struct Acquired {
                IDXGIOutputDuplication *duplication;
                ~Acquired() {
                    duplication->ReleaseFrame();
                }
            };
            {
                const Acquired acquired{duplication_.Get()};
                const bool pointer_changed = update_pointer(info);
                if (info.LastPresentTime.QuadPart) {
                    ComPtr<ID3D11Texture2D> picture;
                    check(resource.As(&picture), "ID3D11Texture2D");
                    copy(*picture.Get());
                } else if (!readable_ || !pointer_changed) {
                    if (!remaining.count())
                        return {};
                    continue;
                }
            }
            const auto timestamp = now_us();
            if (info.AccumulatedFrames > 1)
                stats_.superseded += info.AccumulatedFrames - 1;
            D3D11_MAPPED_SUBRESOURCE view{};
            check(context_->Map(readable_.Get(), 0, D3D11_MAP_READ_WRITE, 0, &view), "Map");
            mapped_ = true;
            const auto width = readable_description_.Width, height = readable_description_.Height;
            const std::span bytes(static_cast<std::byte *>(view.pData),
                                  std::size_t(view.RowPitch) * (height - 1) +
                                      std::size_t(width) * 4);
            painter_.erase(bytes, view.RowPitch);
            if (pointer_visible_)
                painter_.draw(bytes, width, height, view.RowPitch, pointer_, pointer_position_.x,
                              pointer_position_.y);
            const PackedPixels pixels{bytes, width, height, view.RowPitch, PixelOrder::bgrx};
            ++stats_.received;
            return CapturedFrame{pixels, timestamp};
        }
    }
    CaptureStats statistics() const override {
        return stats_;
    }
};
} // namespace
std::unique_ptr<ScreenCapture> open_screen_capture(unsigned, std::span<const std::uint64_t>) {
    return std::make_unique<DxgiCapture>();
}
std::string_view capture_prompt() {
    return "Capturing the primary monitor.";
}
} // namespace cloudy
