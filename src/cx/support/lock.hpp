/**
 * @file lock.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Locks between cx processes, for the parts of the cache more than one may write.
 *
 * `flock` on POSIX (`lock_posix.cpp`), `LockFileEx` on Windows (`lock_win.cpp`), on a file
 * that only exists to be locked. The operating system releases a lock when its process ends,
 * however it ends, so there are no stale locks. The lock files are never removed: a process
 * could be waiting on the removed file while another locks a new one of the same name.
 */
#pragma once

#include "cx/support/error.hpp"

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace cx {

/** @brief An exclusive lock on a file, held until it goes out of scope. */
class FileLock {
public:
    /**
     * @brief Locks a file, waiting while another process (or another FileLock of this one) holds it.
     *
     * On a file system without locks it goes on without one, as cx did before it had them.
     *
     * @param file The lock file; it and its directories are created if missing
     * @param what What the lock protects, for the status line while waiting: "the git cache of `fmt`"
     * @return The lock, or an error if the file can't be created or locked
     */
    static Result<FileLock> acquire(const std::filesystem::path& file, std::string_view what);

    ~FileLock();
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    FileLock(FileLock&& other) noexcept;
    FileLock& operator=(FileLock&& other) noexcept;

    /**
     * @brief Tells whether another process held the lock first, so it may have done the work already.
     *
     * @return Whether acquire() had to wait
     */
    [[nodiscard]] bool waited() const { return waited_; }

private:
    /** A file descriptor, or a Windows `HANDLE`. */
    static constexpr std::intptr_t kInvalid = -1;

    explicit FileLock(std::intptr_t handle) : handle_(handle) {}
    void release() noexcept;

    std::intptr_t handle_ = kInvalid;
    bool waited_ = false;
};

} // namespace cx
