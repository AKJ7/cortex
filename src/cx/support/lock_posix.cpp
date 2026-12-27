/**
 * @file lock_posix.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The POSIX implementation of lock.hpp, through `flock`.
 *
 * Both lock_*.cpp files are compiled everywhere when cx builds itself, so each guards its own
 * platform.
 */
#ifndef _WIN32

#include "cx/support/lock.hpp"

#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace cx {
namespace {

/// Locks, again after a signal; returns 0 or the errno.
int lock(int fd, int operation) {
    while (::flock(fd, operation) != 0) {
        if (errno != EINTR) {
            return errno;
        }
    }
    return 0;
}

/// Whether the file system has no locks (some network ones).
bool unsupported(int error) { return error == ENOTSUP || error == EOPNOTSUPP || error == ENOLCK || error == ENOSYS; }

} // namespace

Result<FileLock> FileLock::acquire(const std::filesystem::path& file, std::string_view what) {
    if (auto made = fs::create_directories(file.parent_path()); !made) {
        return forward_error(made);
    }
    // Close-on-exec: a child that outlives cx (git's background maintenance) must not keep the lock.
    const int fd = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) {
        return fail("could not open the lock file `{}`: {}", file.string(), std::generic_category().message(errno));
    }
    FileLock out{fd};
    int error = lock(fd, LOCK_EX | LOCK_NB);
    if (error == EWOULDBLOCK) {
        term::status("Blocking", "waiting for {}", what);
        out.waited_ = true;
        error = lock(fd, LOCK_EX);
    }
    if (error != 0 && !unsupported(error)) {
        return fail("could not lock `{}`: {}", file.string(), std::generic_category().message(error));
    }
    return out;
}

void FileLock::release() noexcept {
    if (handle_ != kInvalid) {
        ::close(static_cast<int>(std::exchange(handle_, kInvalid))); // which unlocks it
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
