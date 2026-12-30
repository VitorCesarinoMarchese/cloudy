#pragma once
#include <algorithm>
#include <cstdlib>
#include <string_view>
#include <thread>
#ifdef _WIN32
#include <io.h>
#else
#include <cerrno>
#include <unistd.h>
#endif
namespace cloudy {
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
        while (_read(0, &byte, 1) > 0) {
        }
#else
        while (true)
            if (const auto count = read(STDIN_FILENO, &byte, 1);
                count == 0 || (count < 0 && errno != EINTR))
                break;
#endif
        std::_Exit(0);
    }).detach();
}
} // namespace cloudy
