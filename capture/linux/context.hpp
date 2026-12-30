#pragma once
#include <chrono>
#include <memory>
#include <pipewire/pipewire.h>
#include <thread>
namespace cloudy {
struct ContextDelete {
    void operator()(pw_context *context) const {
        pw_context_destroy(context);
    }
};
// PipeWire 0.3.65 can miss a stop that comes while the context's own thread still starts, and
// then waits for that thread forever. So wait until the thread answers, but not for long: a
// version may also start it later.
inline void wait_for_data_thread(pw_context *context) {
    const auto caller = std::this_thread::get_id();
    auto answered_by = caller; // PipeWire answers on the calling thread until its own runs.
    const auto answer = [](spa_loop *, bool, std::uint32_t, const void *, std::size_t, void *data) {
        *static_cast<std::thread::id *>(data) = std::this_thread::get_id();
        return 0;
    };
    for (int attempt = 0; attempt < 100; ++attempt) {
        pw_data_loop_invoke(pw_context_get_data_loop(context), answer, 0, nullptr, 0, true,
                            &answered_by);
        if (answered_by != caller)
            return;
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
}
inline std::unique_ptr<pw_context, ContextDelete> open_capture_context(pw_loop *loop) {
    std::unique_ptr<pw_context, ContextDelete> context(
        pw_context_new(loop, pw_properties_new("module.rt", "false", nullptr), 0));
    if (context)
        wait_for_data_thread(context.get());
    return context;
}
} // namespace cloudy
