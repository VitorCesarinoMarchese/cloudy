#pragma once
namespace cloudy {
// Windows wakes sleeping threads on a 15.6 ms tick by default, which is too
// coarse for packet pacing. Holds a 1 ms tick for its lifetime; no-op on Linux.
#ifdef _WIN32
class TimerResolution {
  public:
    TimerResolution();
    ~TimerResolution();
    TimerResolution(const TimerResolution &) = delete;
    TimerResolution &operator=(const TimerResolution &) = delete;
};
#else
struct [[maybe_unused]] TimerResolution {};
#endif
} // namespace cloudy
