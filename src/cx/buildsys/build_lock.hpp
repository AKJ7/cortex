/**
 * @file build_lock.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief One cx process at a time writes to a project's target directory.
 *
 * Profiles share files there (`target/cx/`, the host tools), so the lock covers all of it.
 */
#pragma once

#include "cx/support/error.hpp"
#include "cx/support/lock.hpp"

#include <filesystem>
#include <optional>
#include <string_view>

namespace cx {

/** The environment variable that tells cx inside a build which target directory is locked already. */
inline constexpr std::string_view kBuildLockVariable = "CX_BUILD_LOCK";

/** @brief The lock on a target directory, held until it goes out of scope. */
class BuildLock {
public:
    /**
     * @brief Locks a target directory, waiting while another cx process builds in it.
     *
     * A generator or build script may run cx in the same project. It would wait for the build
     * that waits for it, so cx goes on without the lock there.
     *
     * @param target_dir The project's target directory; it is created if missing
     * @return The lock, or an error if its file can't be created or locked
     */
    static Result<BuildLock> acquire(const std::filesystem::path& target_dir);

    ~BuildLock();
    BuildLock(const BuildLock&) = delete;
    BuildLock& operator=(const BuildLock&) = delete;
    BuildLock(BuildLock&& other) noexcept;
    BuildLock& operator=(BuildLock&&) = delete;

private:
    explicit BuildLock(std::optional<FileLock> lock) : lock_(std::move(lock)) {}

    /** Empty inside a build that holds the lock, and after a move. */
    std::optional<FileLock> lock_;
};

} // namespace cx
