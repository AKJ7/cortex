/**
 * @file lock_win.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The Windows implementation of lock.hpp, through `LockFileEx`.
 *
 * Both lock_*.cpp files are compiled everywhere when cx builds itself, so each guards its own
 * platform.
 */
#ifdef _WIN32

#include "cx/support/lock.hpp"

#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <cstdint>
#include <filesystem>
#include <string_view>
#include <system_error>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace cx {
namespace {

/// Locks the first byte; returns 0 or the error code.
DWORD lock(HANDLE handle, DWORD flags) {
    OVERLAPPED at{};
    return ::LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | flags, 0, 1, 0, &at) != 0 ? 0 : ::GetLastError();
}

} // namespace

Result<FileLock> FileLock::acquire(const std::filesystem::path& file, std::string_view what) {
    if (auto made = fs::create_directories(file.parent_path()); !made) {
        return forward_error(made);
    }
    // Not inheritable (no security attributes): a child that outlives cx must not keep the lock.
    const HANDLE handle = ::CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return fail("could not open the lock file `{}`: {}", file.string(),
                    std::system_category().message(static_cast<int>(::GetLastError())));
    }
    FileLock out{reinterpret_cast<std::intptr_t>(handle)};
    DWORD error = lock(handle, LOCKFILE_FAIL_IMMEDIATELY);
    if (error == ERROR_LOCK_VIOLATION || error == ERROR_IO_PENDING) {
        term::status("Blocking", "waiting for {}", what);
        out.waited_ = true;
        error = lock(handle, 0);
    }
    if (error != 0 && error != ERROR_NOT_SUPPORTED && error != ERROR_INVALID_FUNCTION) {
        return fail("could not lock `{}`: {}", file.string(), std::system_category().message(static_cast<int>(error)));
    }
    return out;
}

void FileLock::release() noexcept {
    if (handle_ != kInvalid) {
        ::CloseHandle(reinterpret_cast<HANDLE>(std::exchange(handle_, kInvalid))); // which unlocks it
    }
}

FileLock::~FileLock() { release(); }

FileLock::FileLock(FileLock&& other) noexcept
    : handle_(std::exchange(other.handle_, kInvalid)), waited_(other.waited_) {}

FileLock& FileLock::operator=(FileLock&& other) noexcept {
    if (this != &other) {
        release();
        handle_ = std::exchange(other.handle_, kInvalid);
        waited_ = other.waited_;
    }
    return *this;
}

} // namespace cx

#endif
