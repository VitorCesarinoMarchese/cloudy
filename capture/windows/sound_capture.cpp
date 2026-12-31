#include "capture/shared_apps.hpp"
#include "capture/sound.hpp"
#include "common/runtime.hpp"
#include "media/sound_mixer.hpp"
#include "platform/windows_sound.hpp"
#include <audiopolicy.h>
#include <tlhelp32.h>
#include <atomic>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
namespace cloudy {
namespace {
using Microsoft::WRL::ComPtr;
// Windows 10 version 2004 and newer record single programs. MinGW has no header for it.
struct ProcessLoopback {
    int activation_type = 1; // AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK
    DWORD process = 0;
    int mode = 0; // PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE
};
constexpr DWORD oldest_windows = 19041;

// Windows calls this back on a thread of its own, maybe after nobody waits any more.
class Activation final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
    std::atomic<ULONG> references_{1};

  public:
    Event done = make_event(true);
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **result) override {
        if (id == __uuidof(IUnknown) || id == __uuidof(IActivateAudioInterfaceCompletionHandler))
            *result = static_cast<IActivateAudioInterfaceCompletionHandler *>(this);
        else if (id == __uuidof(IAgileObject))
            *result = static_cast<IAgileObject *>(this);
        else {
            *result = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++references_;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto left = --references_;
        if (!left)
            delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE
    ActivateCompleted(IActivateAudioInterfaceAsyncOperation *) override {
        SetEvent(done.get());
        return S_OK;
    }
};

struct Recording {
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> samples;
    Recording(std::uint32_t process, HANDLE arrived) {
        ProcessLoopback parameters;
        parameters.process = process;
        PROPVARIANT wrapped{};
        wrapped.vt = VT_BLOB;
        wrapped.blob.cbSize = sizeof(parameters);
        wrapped.blob.pBlobData = reinterpret_cast<BYTE *>(&parameters);
        ComPtr<Activation> activation;
        activation.Attach(new Activation);
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        check(ActivateAudioInterfaceAsync(L"VAD\\Process_Loopback", __uuidof(IAudioClient), &wrapped,
                                          activation.Get(), &operation),
              "ActivateAudioInterfaceAsync");
        if (WaitForSingleObject(activation->done.get(), 2000) != WAIT_OBJECT_0)
            throw std::runtime_error("Windows did not answer");
        HRESULT result = E_FAIL;
        ComPtr<IUnknown> activated;
        check(operation->GetActivateResult(&result, &activated), "GetActivateResult");
        check(result, "recording a program");
        check(activated.As(&client), "IAudioClient");
        const auto format = sound_format();
        constexpr REFERENCE_TIME buffer = 2000000; // 200 ms, so that a busy PC loses nothing.
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                 AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                 buffer, 0, &format, nullptr),
              "IAudioClient::Initialize");
        check(client->SetEventHandle(arrived), "SetEventHandle");
        check(client->GetService(IID_PPV_ARGS(&samples)), "IAudioCaptureClient");
        check(client->Start(), "IAudioClient::Start");
    }
};

std::vector<RunningProgram> running_programs() {
    std::vector<RunningProgram> result;
    const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (list == INVALID_HANDLE_VALUE)
        return result;
    const Event closes(list);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(list, &entry); more; more = Process32NextW(list, &entry)) {
        std::string name;
        for (const auto *letter = entry.szExeFile; *letter; ++letter) {
            const auto small = *letter >= L'A' && *letter <= L'Z' ? *letter + 32 : *letter;
            name += small < 128 ? static_cast<char>(small) : '?';
        }
        result.push_back({entry.th32ProcessID, entry.th32ParentProcessID, std::move(name)});
    }
    return result;
}

// Records from the programs themselves rather than from the speakers, because only there can
// the voice chat still be left out.
class WindowsSoundCapture final : public SoundCapture {
    SoundReady ready_;
    Event stop_ = make_event(true), arrived_ = make_event(false);
    std::mutex mutex_; // Guards recordings_ and mixer_.
    std::map<std::uint32_t, Recording> recordings_;
    SoundMixer mixer_;
    std::set<std::uint32_t> failed_; // Only for the thread that looks for programs.
    std::jthread finder_, reader_;

    static std::vector<std::uint32_t> playing_programs(IMMDeviceEnumerator &devices) {
        std::vector<std::uint32_t> result;
        ComPtr<IMMDeviceCollection> speakers;
        UINT speaker_count = 0;
        // Not only the default ones: Windows can send each program to other speakers.
        check(devices.EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &speakers),
              "EnumAudioEndpoints");
        check(speakers->GetCount(&speaker_count), "IMMDeviceCollection::GetCount");
        for (UINT i = 0; i < speaker_count; ++i) {
            ComPtr<IMMDevice> speaker;
            ComPtr<IAudioSessionManager2> manager;
            ComPtr<IAudioSessionEnumerator> sessions;
            int session_count = 0;
            if (FAILED(speakers->Item(i, &speaker)) ||
                FAILED(speaker->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                         reinterpret_cast<void **>(manager.GetAddressOf()))) ||
                FAILED(manager->GetSessionEnumerator(&sessions)) ||
                FAILED(sessions->GetCount(&session_count)))
                continue; // Unplugged just now.
            for (int j = 0; j < session_count; ++j) {
                ComPtr<IAudioSessionControl> session;
                ComPtr<IAudioSessionControl2> details;
                AudioSessionState state = AudioSessionStateExpired;
                DWORD process = 0;
                // Also paused programs, so that the start of their sound is not lost.
                if (SUCCEEDED(sessions->GetSession(j, &session)) &&
                    SUCCEEDED(session->GetState(&state)) && state != AudioSessionStateExpired &&
                    SUCCEEDED(session.As(&details)) &&
                    SUCCEEDED(details->GetProcessId(&process)) && process)
                    result.push_back(process);
            }
        }
        return result;
    }
    void update(IMMDeviceEnumerator &devices) {
        const auto running = running_programs();
        const auto wanted = shared_apps(running, playing_programs(devices));
        const auto is_wanted = [&](std::uint32_t id) { return std::ranges::contains(wanted, id); };
        {
            const std::lock_guard lock(mutex_);
            std::erase_if(recordings_, [&](const auto &recording) {
                if (is_wanted(recording.first))
                    return false;
                mixer_.remove(recording.first);
                return true;
            });
        }
        std::erase_if(failed_, [&](std::uint32_t id) { return !is_wanted(id); });
        for (const auto id : wanted) {
            if (recordings_.contains(id) || failed_.contains(id)) // Only this thread changes them.
                continue;
            try {
                Recording recording(id, arrived_.get());
                const std::lock_guard lock(mutex_);
                recordings_.emplace(id, std::move(recording));
            } catch (const std::exception &error) { // The other programs are still worth hearing.
                failed_.insert(id);
                std::ostringstream line;
                line << "Sound: one program is missing, " << error.what() << '\n';
                std::cerr << line.str();
            }
        }
    }
    void find() {
        const ComThread com;
        const auto devices = open_sound_devices();
        do {
            try {
                update(*devices.Get());
            } catch (const std::exception &) { // Such as while the sound service restarts.
            }
        } while (WaitForSingleObject(stop_.get(), 500) == WAIT_TIMEOUT);
        const std::lock_guard lock(mutex_);
        recordings_.clear(); // While this thread still has COM.
    }
    static void read(Recording &recording, auto take) {
        static constexpr std::array<float, sound_block> silence{};
        UINT32 waiting = 0;
        while (SUCCEEDED(recording.samples->GetNextPacketSize(&waiting)) && waiting) {
            BYTE *data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (recording.samples->GetBuffer(&data, &frames, &flags, nullptr, nullptr) != S_OK)
                return;
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                for (std::size_t left = std::size_t(frames) * sound_channels; left;) {
                    const auto count = std::min(left, silence.size());
                    take(std::span(silence).first(count));
                    left -= count;
                }
            else
                take(std::span(reinterpret_cast<const float *>(data),
                               std::size_t(frames) * sound_channels));
            recording.samples->ReleaseBuffer(frames);
        }
    }
    void record() {
        const ComThread com;
        const std::array<HANDLE, 2> events{stop_.get(), arrived_.get()};
        while (WaitForMultipleObjects(2, events.data(), FALSE, 10) != WAIT_OBJECT_0) {
            const std::lock_guard lock(mutex_);
            const auto now = now_us();
            for (auto &[id, recording] : recordings_)
                read(recording,
                     [&](std::span<const float> samples) { mixer_.add(id, samples, now); });
            mixer_.mix(now, ready_);
        }
    }

  public:
    explicit WindowsSoundCapture(SoundReady ready) : ready_(std::move(ready)) {
        OSVERSIONINFOW version{};
        version.dwOSVersionInfoSize = sizeof(version);
        // GetVersionEx would report an older Windows to a program without a manifest.
        const auto get_version = reinterpret_cast<LONG(WINAPI *)(OSVERSIONINFOW *)>(
            reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll"), "RtlGetVersion")));
        if (!get_version || get_version(&version) || version.dwBuildNumber < oldest_windows)
            throw std::runtime_error("sharing it needs Windows 10 version 2004 or newer");
        const ComThread com;
        (void)open_sound_devices(); // Fails here rather than on the thread.
        finder_ = std::jthread([this] { find(); });
        reader_ = std::jthread([this] { record(); });
    }
    ~WindowsSoundCapture() override {
        SetEvent(stop_.get());
        finder_.join();
        reader_.join();
    }
};
} // namespace
std::unique_ptr<SoundCapture> open_sound_capture(SoundReady ready) {
    return std::make_unique<WindowsSoundCapture>(std::move(ready));
}
} // namespace cloudy
