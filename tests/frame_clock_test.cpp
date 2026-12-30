#include "capture/frame_clock.hpp"
#include <stdexcept>
#include <vector>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)
namespace {
using namespace std::chrono;
using cloudy::FrameClock;
struct Result {
    double rate, mean_age_ms, late_age_ms;
};
// Reads a simulated source for 20 seconds, spending work on each frame.
Result simulate(double source_hz, unsigned fps, nanoseconds phase, nanoseconds stall = {}) {
    const FrameClock::Time start{};
    const nanoseconds interval(static_cast<std::int64_t>(1e9 / source_hz)), work = milliseconds(6);
    FrameClock clock(nanoseconds(1000000000 / fps), start);
    auto now = start;
    std::int64_t last = -1;
    unsigned frames = 0;
    double total = 0, late = 0;
    while (now < start + seconds(20)) {
        now = std::max(now, clock.due());
        auto newest = (now - start - phase) / interval; // The latest one that has arrived.
        if (newest <= last) {
            newest = last + 1;
            now = start + phase + interval * newest;
        }
        last = newest;
        const auto arrived = start + phase + interval * newest;
        const double age = duration<double, std::milli>(now - arrived).count();
        ++frames;
        if (frames > 30) {
            total += age;
            late = std::max(late, age);
        }
        now += work;
        if (stall.count() && frames % 40 == 0)
            now += stall;
        clock.frame(arrived, interval, now);
    }
    return {frames / 20.0, total / (frames - 30), late};
}
} // namespace
int main() {
    for (const auto phase :
         {milliseconds(1), milliseconds(5), milliseconds(11), milliseconds(15)}) {
        for (const auto &[source, fps] : std::vector<std::pair<double, unsigned>>{
                 {60, 60}, {60, 30}, {59.94, 60}, {30, 30}, {120, 60}, {240, 30}}) {
            const auto result = simulate(source, fps, phase);
            CHECK(result.late_age_ms <= 1.1);
            CHECK(result.rate > fps * 0.99 && result.rate < fps * 1.01);
        }
        // A stall must not leave later frames waiting.
        const auto stalled = simulate(60, 60, phase, milliseconds(40));
        CHECK(stalled.mean_age_ms < 2);
        CHECK(stalled.rate > 56);
        // Rates that do not divide evenly keep the wanted rate.
        for (const double source : {75.0, 144.0, 165.0}) {
            const auto result = simulate(source, 60, phase);
            CHECK(result.rate > 59 && result.rate < 60.5);
        }
    }
    // Without a known interval it is a plain timer.
    const FrameClock::Time start{};
    FrameClock clock(milliseconds(20), start);
    clock.frame(start, {}, start + milliseconds(5));
    CHECK(clock.due() == start + milliseconds(20));
    clock.frame(start, {}, start + milliseconds(90));
    CHECK(clock.due() == start + milliseconds(90));
}
