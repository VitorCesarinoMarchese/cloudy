// Plays tones from copies of this program with the names of a game, a call and Cloudy's own viewer.
// Only the games may be recorded. With --tone it is one of those copies.
#include "capture/sound.hpp"
#include "render/sound_output.hpp"
#include <algorithm>
#include <cmath>
#include <complex>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <numbers>
#include <string>
#include <thread>
#include <windows.h>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)
using namespace cloudy;
namespace {
void play_tone(double frequency) {
    std::uint64_t frame = 0;
    const auto output = open_sound_output([&](std::span<float> out) {
        for (std::size_t i = 0; i + 1 < out.size(); i += 2, ++frame)
            out[i] = out[i + 1] =
                static_cast<float>(0.2 * std::sin(2 * std::numbers::pi * frequency *
                                                  static_cast<double>(frame) / sound_rate));
    });
    Sleep(30000);
}
class Program {
    PROCESS_INFORMATION process_{};

  public:
    Program(const std::filesystem::path &path, int frequency) {
        std::wstring command = L"\"" + path.wstring() + L"\" --tone " + std::to_wstring(frequency);
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        CHECK(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                             &startup, &process_));
    }
    Program(const Program &) = delete;
    Program &operator=(const Program &) = delete;
    ~Program() {
        TerminateProcess(process_.hProcess, 0);
        WaitForSingleObject(process_.hProcess, 5000);
        CloseHandle(process_.hThread);
        CloseHandle(process_.hProcess);
    }
};
// The amplitude of one frequency in the left channel, from 0 to 1.
double strength(std::span<const float> samples, double frequency) {
    std::complex<double> sum;
    const auto count = samples.size() / 2;
    for (std::size_t i = 0; i < count; ++i)
        sum +=
            static_cast<double>(samples[i * 2]) *
            std::polar(1.0, 2 * std::numbers::pi * frequency * static_cast<double>(i) / sound_rate);
    return 2 * std::abs(sum) / static_cast<double>(count);
}
} // namespace
int main(int argc, char **argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--tone") {
            play_tone(std::stod(argv[2]));
            return 0;
        }
        try {
            (void)open_sound_output([](std::span<float> out) { std::ranges::fill(out, 0.0F); });
        } catch (const std::exception &error) {
            std::cout << "skipped: " << error.what() << '\n';
            return 77;
        }
        std::wstring own(32768, L'\0');
        own.resize(GetModuleFileNameW(nullptr, own.data(), static_cast<DWORD>(own.size())));
        const auto folder =
            std::filesystem::path(own).parent_path() / "windows-sound-test-programs";
        std::filesystem::create_directories(folder);
        const auto copy = [&](const char *name) {
            std::filesystem::copy_file(own, folder / name,
                                       std::filesystem::copy_options::overwrite_existing);
            return folder / name;
        };
        const auto game = copy("game.exe"), other = copy("music.exe"), call = copy("Discord.exe"),
                   viewer = copy("cloudy-client.exe");
        {
            const Program first(game, 440), talking(call, 1000), watching(viewer, 600);
            std::mutex mutex;
            std::vector<float> heard;
            const auto capture =
                open_sound_capture([&](std::span<const float, sound_block> samples) {
                    const std::lock_guard lock(mutex);
                    heard.insert(heard.end(), samples.begin(), samples.end());
                });
            Sleep(2000);
            const Program later(other, 700); // Starts to play while the sound is shared.
            Sleep(3000);
            const std::lock_guard lock(mutex);
            const auto second = std::size_t(sound_rate) * sound_channels;
            std::cout << "Blocks: " << heard.size() / sound_block << '\n';
            CHECK(heard.size() > 4 * second && heard.size() < 6 * second);
            const auto end = std::span(heard).last(second);
            for (const auto frequency : {440, 700, 1000, 600})
                std::cout << frequency << " Hz: " << strength(end, frequency) << '\n';
            // Another volume for the whole PC does not change what is recorded.
            CHECK(std::abs(strength(end, 440) - 0.2) < 0.02);
            CHECK(std::abs(strength(end, 700) - 0.2) < 0.02);
            CHECK(strength(end, 1000) < 0.001 && strength(end, 600) < 0.001);
        }
        std::filesystem::remove_all(folder);
        std::cout << "Windows sound tests passed\n";
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
