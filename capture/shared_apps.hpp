#pragma once
#include "capture/voice_apps.hpp"
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>
namespace cloudy {
struct RunningProgram {
    std::uint32_t id, parent;
    std::string name;
};
// Which of the playing programs to record. Windows records a program only together with all
// those it started, so a program must not have started a voice app, and is not recorded again
// when the one that started it already is.
inline std::vector<std::uint32_t> shared_apps(std::span<const RunningProgram> running,
                                              std::span<const std::uint32_t> playing) {
    std::map<std::uint32_t, const RunningProgram *> programs;
    for (const auto &program : running)
        programs.emplace(program.id, &program);
    // Calls visit with each one that led to this program, nearest first, until it returns true.
    const auto any_above = [&](std::uint32_t id, auto visit) {
        std::set<std::uint32_t> seen; // Windows reuses numbers, so they can form a circle.
        for (auto at = programs.find(id); at != programs.end() && seen.insert(at->first).second;
             at = programs.find(at->second->parent))
            if (at->first != id && visit(at->first))
                return true;
        return false;
    };
    std::set<std::uint32_t> voice, unsafe;
    for (const auto &[id, program] : programs) {
        const bool is_voice = is_voice_app(program->name);
        if (is_voice)
            voice.insert(id);
        // The desktop starts nearly everything, also later. Cloudy would repeat itself.
        if (is_voice || program->name.starts_with("cloudy") || program->name == "explorer.exe") {
            unsafe.insert(id);
            any_above(id, [&](std::uint32_t above) {
                unsafe.insert(above);
                return false;
            });
        }
    }
    std::set<std::uint32_t> chosen;
    for (const auto id : playing)
        if (programs.contains(id) && !unsafe.contains(id) &&
            !any_above(id, [&](std::uint32_t above) { return voice.contains(above); }))
            chosen.insert(id);
    std::vector<std::uint32_t> result;
    for (const auto id : chosen)
        if (!any_above(id, [&](std::uint32_t above) { return chosen.contains(above); }))
            result.push_back(id);
    return result;
}
} // namespace cloudy
