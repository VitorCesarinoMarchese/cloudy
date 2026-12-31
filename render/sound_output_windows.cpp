#include "platform/windows_sound.hpp"
#include "render/sound_output.hpp"
#include <future>
#include <string>
#include <thread>
#include <utility>
namespace cloudy {
namespace {
using Microsoft::WRL::ComPtr;
class WindowsSoundOutput final : public SoundOutput {
    struct Speakers {
        std::wstring id;
        ComPtr<IAudioClient> client;
        ComPtr<IAudioRenderClient> samples;
        UINT32 size = 0;
    };
    std::function<void(std::span<float>)> fill_;
    Event stop_ = make_event(true), ready_ = make_event(false);
    std::jthread thread_;

    static ComPtr<IMMDevice> default_speakers(IMMDeviceEnumerator &devices, std::wstring &id) {
        ComPtr<IMMDevice> device;
        if (FAILED(devices.GetDefaultAudioEndpoint(eRender, eConsole, &device)))
            throw std::runtime_error("this PC has no speakers or headphones");
        LPWSTR text = nullptr;
        check(device->GetId(&text), "IMMDevice::GetId");
        id = text;
        CoTaskMemFree(text);
        return device;
    }
    Speakers open(IMMDeviceEnumerator &devices) {
        Speakers speakers;
        const auto device = default_speakers(devices, speakers.id);
        check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                               reinterpret_cast<void **>(speakers.client.GetAddressOf())),
              "opening the speakers");
        const auto format = sound_format();
        constexpr REFERENCE_TIME buffer = 200000; // 20 ms, to stay close to the picture.
        check(speakers.client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                          AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                              AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                              AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                          buffer, 0, &format, nullptr),
              "IAudioClient::Initialize");
        check(speakers.client->SetEventHandle(ready_.get()), "SetEventHandle");
        check(speakers.client->GetBufferSize(&speakers.size), "GetBufferSize");
        check(speakers.client->GetService(IID_PPV_ARGS(&speakers.samples)), "IAudioRenderClient");
        check(speakers.client->Start(), "IAudioClient::Start");
        return speakers;
    }
    bool fill(Speakers &speakers) {
        UINT32 waiting = 0;
        BYTE *data = nullptr;
        if (FAILED(speakers.client->GetCurrentPadding(&waiting)))
            return false;
        const auto frames = speakers.size - waiting;
        if (!frames)
            return true;
        if (FAILED(speakers.samples->GetBuffer(frames, &data)))
            return false;
        fill_({reinterpret_cast<float *>(data), std::size_t(frames) * sound_channels});
        return SUCCEEDED(speakers.samples->ReleaseBuffer(frames, 0));
    }
    // Follows the user to other speakers, such as a headset that was just plugged in.
    void play(ComPtr<IMMDeviceEnumerator> devices, Speakers speakers) noexcept {
        const std::array<HANDLE, 2> events{stop_.get(), ready_.get()};
        auto looked = GetTickCount64();
        bool works = true;
        DWORD event = 0;
        while ((event = WaitForMultipleObjects(2, events.data(), FALSE, 500)) != WAIT_OBJECT_0) {
            if (works && event == WAIT_OBJECT_0 + 1)
                works = fill(speakers);
            if (GetTickCount64() - looked < 1000)
                continue;
            looked = GetTickCount64();
            try {
                std::wstring id;
                default_speakers(*devices.Get(), id);
                if (!works || id != speakers.id) {
                    speakers = {};
                    speakers = open(*devices.Get());
                    works = true;
                }
            } catch (const std::exception &) { // None right now. Look again in a second.
                works = false;
            }
        }
    }

  public:
    explicit WindowsSoundOutput(std::function<void(std::span<float>)> fill)
        : fill_(std::move(fill)) {
        std::promise<void> opened;
        auto result = opened.get_future();
        thread_ = std::jthread([this, &opened] {
            try {
                const ComThread com;
                const auto devices = open_sound_devices();
                auto speakers = open(*devices.Get());
                opened.set_value(); // Gone after this.
                play(devices, std::move(speakers));
            } catch (...) {
                opened.set_exception(std::current_exception());
            }
        });
        result.get();
    }
    ~WindowsSoundOutput() override {
        SetEvent(stop_.get());
        thread_.join();
    }
};
} // namespace
std::unique_ptr<SoundOutput> open_sound_output(std::function<void(std::span<float>)> fill) {
    return std::make_unique<WindowsSoundOutput>(std::move(fill));
}
} // namespace cloudy
