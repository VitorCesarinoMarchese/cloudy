#pragma once
#include "codec/sound.hpp"
#include "platform/windows_error.hpp"
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <memory>
#include <wrl/client.h>
namespace cloudy {
// COM on this thread. Every thread that uses sound needs its own.
class ComThread {
  public:
    ComThread() {
        check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx");
    }
    ComThread(const ComThread &) = delete;
    ComThread &operator=(const ComThread &) = delete;
    ~ComThread() {
        CoUninitialize();
    }
};
struct HandleDelete {
    void operator()(HANDLE handle) const {
        CloseHandle(handle);
    }
};
using Event = std::unique_ptr<void, HandleDelete>;
inline Event make_event(bool stays_set) {
    Event event(CreateEventW(nullptr, stays_set, FALSE, nullptr));
    if (!event)
        fail("CreateEvent", HRESULT_FROM_WIN32(GetLastError()));
    return event;
}
// The format in codec/sound.hpp.
inline WAVEFORMATEX sound_format() {
    WAVEFORMATEX format{};
    format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    format.nChannels = sound_channels;
    format.nSamplesPerSec = sound_rate;
    format.wBitsPerSample = 32;
    format.nBlockAlign = sizeof(float) * sound_channels;
    format.nAvgBytesPerSec = sound_rate * format.nBlockAlign;
    return format;
}
inline Microsoft::WRL::ComPtr<IMMDeviceEnumerator> open_sound_devices() {
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> devices;
    check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                           IID_PPV_ARGS(&devices)),
          "MMDeviceEnumerator");
    return devices;
}
} // namespace cloudy
