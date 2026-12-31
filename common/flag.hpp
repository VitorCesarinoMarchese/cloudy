#pragma once
#include <algorithm>
#include <string_view>
namespace cloudy {
// Removes an option without a value from the arguments. False if it is not there.
inline bool take_flag(int &argc, char **argv, std::string_view flag) {
    const auto end = argv + argc;
    const auto found = std::find(argv, end, flag);
    if (found == end)
        return false;
    std::move(found + 1, end + 1, found); // Includes the final null pointer.
    --argc;
    return true;
}
} // namespace cloudy
