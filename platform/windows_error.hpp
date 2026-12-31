#pragma once
#include <windows.h>
#include <cstdio>
#include <stdexcept>
#include <string>
namespace cloudy {
[[noreturn]] inline void fail(const char *operation, HRESULT result) {
    char code[16]{};
    std::snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(result));
    throw std::runtime_error(std::string(operation) + " failed: " + code);
}
inline void check(HRESULT result, const char *operation) {
    if (FAILED(result))
        fail(operation, result);
}
} // namespace cloudy
