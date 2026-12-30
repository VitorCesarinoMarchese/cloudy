#include "transport/send_speed.hpp"
#include <stdexcept>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)
int main() {
    using cloudy::SendSpeed;
    using std::chrono::milliseconds, std::chrono::microseconds;
    constexpr std::uint64_t second = 1000000;
    std::uint64_t now = 5 * second;
    SendSpeed control(now);
    const auto run = [&](std::uint64_t seconds) {
        for (std::uint64_t i = 0; i < seconds * 100; ++i)
            control.tick(now += second / 100);
    };
    run(1);
    CHECK(control.speed() == 1);
    CHECK(control.window(milliseconds(20), 30000) == milliseconds(20));
    run(1);
    CHECK(control.speed() == 2);
    run(3);
    CHECK(control.speed() == 16);
    CHECK(control.window(milliseconds(20), 30000) == microseconds(1250));
    // A large frame stays below 300 Mbit/s, and a window never grows.
    CHECK(control.window(milliseconds(20), 300000) == milliseconds(8));
    CHECK(control.window(milliseconds(20), 3000000) == milliseconds(20));
    CHECK(control.window(milliseconds(0), 30000) == milliseconds(0));

    // A loss at the raised speed holds it down, for longer each time.
    control.lost(now);
    CHECK(control.speed() == 1);
    run(9);
    CHECK(control.speed() == 1);
    run(1);
    CHECK(control.speed() == 2);
    control.lost(now);
    control.lost(now + second); // Late news of the same loss must not add to the wait.
    run(19);
    CHECK(control.speed() == 1);
    run(1);
    CHECK(control.speed() == 2);

    // Losses that happen anyway keep the careful default without growing the wait.
    control.lost(now);
    for (int i = 0; i < 100; ++i) {
        run(1);
        control.lost(now);
        CHECK(control.speed() == 1);
    }
    run(2);
    CHECK(control.speed() == 2);
}
