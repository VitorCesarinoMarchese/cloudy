// Captures a window of known colors from the real desktop. Exits with 77, which
// CTest reports as skipped, where Windows offers no desktop to duplicate.
#include "capture/capture.hpp"
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <windows.h>
namespace {
void require(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
constexpr int left = 100, top = 80, width = 240, height = 160;
COLORREF color = RGB(200, 40, 90);
LRESULT CALLBACK handle(HWND window, UINT message, WPARAM first, LPARAM second) {
    if (message != WM_PAINT)
        return DefWindowProcW(window, message, first, second);
    PAINTSTRUCT paint{};
    const auto context = BeginPaint(window, &paint);
    const auto brush = CreateSolidBrush(color);
    FillRect(context, &paint.rcPaint, brush);
    DeleteObject(brush);
    EndPaint(window, &paint);
    return 0;
}
void pump() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        DispatchMessageW(&message);
}
bool matches(const cloudy::PackedPixels &pixels) {
    const auto offset = std::size_t(top + height / 2) * pixels.stride + (left + width / 2) * 4;
    const int expected[3]{GetBValue(color), GetGValue(color), GetRValue(color)};
    for (std::size_t i = 0; i < 3; ++i)
        if (std::abs(std::to_integer<int>(pixels.bytes[offset + i]) - expected[i]) > 2)
            return false;
    return true;
}
} // namespace
int main() {
    using namespace cloudy;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::unique_ptr<ScreenCapture> capture;
    try {
        capture = open_screen_capture(30);
    } catch (const std::exception &error) {
        std::cout << "SKIP: " << error.what() << '\n';
        return 77;
    }
    try {
        WNDCLASSW type{};
        type.lpfnWndProc = handle;
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpszClassName = L"cloudy-capture-test";
        require(RegisterClassW(&type), "cannot register the test window");
        const auto window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, type.lpszClassName,
                                            L"", WS_POPUP | WS_VISIBLE, left, top, width, height,
                                            nullptr, nullptr, type.hInstance, nullptr);
        require(window != nullptr, "cannot create the test window");
        for (const auto wanted : {RGB(200, 40, 90), RGB(20, 170, 60), RGB(30, 60, 220)}) {
            color = wanted;
            InvalidateRect(window, nullptr, FALSE);
            bool seen = false;
            for (int attempt = 0; attempt < 100 && !seen; ++attempt) {
                pump();
                const auto frame = capture->next(std::chrono::milliseconds(50));
                if (!frame)
                    continue;
                const auto &pixels = std::get<PackedPixels>(frame->pixels);
                require(valid_pixels(pixels), "invalid captured layout");
                require(pixels.width == static_cast<unsigned>(GetSystemMetrics(SM_CXSCREEN)) &&
                            pixels.height == static_cast<unsigned>(GetSystemMetrics(SM_CYSCREEN)),
                        "captured size differs from the monitor");
                seen = matches(pixels);
                capture->release();
                capture->release(); // Releasing twice is harmless.
            }
            require(seen, "the window's color never appeared in the capture");
        }
        DestroyWindow(window);
        pump();
        const auto stats = capture->statistics();
        require(stats.received >= 3 && !stats.malformed, "unexpected capture statistics");
        capture.reset();
        DWORD before = 0, after = 0;
        for (int i = 0; i < 12; ++i) { // Owners must give everything back.
            open_screen_capture(30)->next(std::chrono::milliseconds(20));
            if (i == 3)
                GetProcessHandleCount(GetCurrentProcess(), &before);
        }
        GetProcessHandleCount(GetCurrentProcess(), &after);
        std::cout << "Captured " << stats.received << " pictures; handles " << before << " -> "
                  << after << '\n';
        require(after <= before + 2, "capture left handles open");
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
