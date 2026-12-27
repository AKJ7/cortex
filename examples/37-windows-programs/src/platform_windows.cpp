#ifdef _WIN32

#include <pathkit/pathkit.hpp>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <array>

namespace pathkit {

char separator() {
    return '\\';
}

std::string temp_directory() {
    std::array<char, MAX_PATH + 1> buffer{};
    const DWORD length = GetTempPathA(static_cast<DWORD>(buffer.size()), buffer.data());
    return length < buffer.size() ? std::string{buffer.data(), length} : std::string{};
}

} // namespace pathkit

#endif
