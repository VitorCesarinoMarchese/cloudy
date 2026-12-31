#pragma once
#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>
namespace cloudy {
// Whether this program or stream name belongs to a call. Friends on that call would hear
// their own voices again if its sound were shared.
inline bool is_voice_app(std::string_view name) {
    static constexpr std::array<std::string_view, 20> apps{"discord",
                                                           "vesktop",
                                                           "webcord",
                                                           "legcord",
                                                           "armcord",
                                                           "goofcord",
                                                           "equibop",
                                                           "teamspeak",
                                                           "ts3client",
                                                           "mumble",
                                                           "zoom",
                                                           "skype",
                                                           "teams-for-linux",
                                                           "signal-desktop",
                                                           "element-desktop",
                                                           "teams.exe",
                                                           "signal.exe",
                                                           "element.exe",
                                                           "whatsapp",
                                                           "webrtc voiceengine"};
    std::string lower(name);
    std::ranges::transform(lower, lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return std::ranges::any_of(
        apps, [&](std::string_view app) { return lower.find(app) != std::string::npos; });
}
} // namespace cloudy
