#pragma once
#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <io.h>
#else
#include <cerrno>
#include <unistd.h>
#endif
namespace cloudy {
// Lines that the parent wrote to standard input.
class ParentLines {
    std::mutex mutex_;
    std::vector<std::string> lines_;
    std::string partial_;

  public:
    static ParentLines &instance() {
        static auto &lines = *new ParentLines; // Never destroyed: its thread outlives main.
        return lines;
    }
    void add(char byte) {
        const std::lock_guard lock(mutex_);
        if (byte != '\n') {
            if (partial_.size() < 100)
                partial_ += byte;
            return;
        }
        if (lines_.size() < 100) // Without a reader, they must not pile up.
            lines_.push_back(partial_);
        partial_.clear();
    }
    std::vector<std::string> take() {
        const std::lock_guard lock(mutex_);
        return std::exchange(lines_, {});
    }
};
// With --stop-on-eof, the program ends when its standard input closes. A parent that keeps
// that pipe open then takes the stream down with it, even if the parent crashes.
inline void take_stop_on_eof(int &argc, char **argv) {
    const auto end = argv + argc;
    const auto found =
        std::find_if(argv, end, [](std::string_view option) { return option == "--stop-on-eof"; });
    if (found == end)
        return;
    std::move(found + 1, end + 1, found); // Includes the final null pointer.
    --argc;
    // Not through stdio: a blocked read would hold its lock, and a normal exit waits for that.
    std::thread([] {
        char byte;
#ifdef _WIN32
        while (_read(0, &byte, 1) > 0)
            ParentLines::instance().add(byte);
#else
        while (true) {
            const auto count = read(STDIN_FILENO, &byte, 1);
            if (count == 1)
                ParentLines::instance().add(byte);
            else if (count == 0 || errno != EINTR)
                break;
        }
#endif
        std::_Exit(0);
    }).detach();
}
} // namespace cloudy
