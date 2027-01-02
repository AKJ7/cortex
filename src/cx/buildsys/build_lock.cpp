/**
 * @file build_lock.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Locking a project's target directory between cx processes.
 */
#include "cx/buildsys/build_lock.hpp"

#include "cx/support/process.hpp"

#include <cstdlib>
#include <format>
#include <string>
#include <utility>

namespace cx {

Result<BuildLock> BuildLock::acquire(const std::filesystem::path& target_dir) {
    const auto file = target_dir / "cx" / "build.lock";
    const std::string variable{kBuildLockVariable};
    if (const char* held = std::getenv(variable.c_str()); held != nullptr && file.string() == held) {
        return BuildLock{std::nullopt};
    }
    return FileLock::acquire(file, std::format("another build in `{}`", target_dir.string()))
        .and_then([&](FileLock lock) {
            return process::set_environment(variable, file.string()).transform([&] {
                return BuildLock{std::move(lock)};
            });
        });
}

BuildLock::BuildLock(BuildLock&& other) noexcept : lock_(std::exchange(other.lock_, std::nullopt)) {}

BuildLock::~BuildLock() {
    if (lock_) {
        // What cx starts from here on, such as the program of `cx run`, isn't part of the build.
        (void)process::set_environment(std::string{kBuildLockVariable}, "");
    }
}

} // namespace cx
