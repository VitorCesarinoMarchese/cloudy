#include "media/stream_size.hpp"
#include <stdexcept>
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x))                                                                                  \
            throw std::runtime_error(#x);                                                          \
    } while (false)
int main() {
    using namespace cloudy;
    const Dimensions full{1920, 1080};
    StreamSize size;
    CHECK((size.fit(full, 0) == full));
    CHECK((size.fit(full, 1100000) == full));
    CHECK((size.fit(full, 1000000) == Dimensions{1280, 720}));
    CHECK((size.fit(full, 1100000) == Dimensions{1280, 720})); // Not enough to spare yet.
    CHECK((size.fit(full, 1600000) == full));
    CHECK((size.fit(full, 128000) == Dimensions{640, 360})); // Several steps at once.
    CHECK((size.fit(full, 8000000) == full));
    StreamSize small;
    CHECK((small.fit({640, 360}, 128000) == Dimensions{640, 360}));
    CHECK((small.fit({2, 2}, 128000) == Dimensions{2, 2}));
}
