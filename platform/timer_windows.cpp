#include "platform/timer.hpp"
#include <windows.h>
#include <mmsystem.h>
#include <stdexcept>
namespace cloudy {
TimerResolution::TimerResolution() {
    if (timeBeginPeriod(1) != TIMERR_NOERROR)
        throw std::runtime_error("cannot set 1 ms timer resolution");
}
TimerResolution::~TimerResolution() {
    timeEndPeriod(1);
}
} // namespace cloudy
