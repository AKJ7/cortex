/**
 * @file watch.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx watch` (roadmap 41): which files to watch, noticing changes, and debouncing.
 *
 * Watching is polling: every few hundred milliseconds cx compares each watched file's
 * modification time and size with the last ones it saw. That needs no platform API, and
 * a few thousand files are cheap to check. The rest of `cx watch` (running the commands)
 * is in the CLI.
 */
#pragma once

#include "cx/project/manifest.hpp"
#include "cx/support/error.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cx::watch {

/** @brief What `cx watch` looks at. */
struct Spec {
    /** Directories watched recursively (`src/`, `include/`, ...). */
    std::vector<std::filesystem::path> dirs = {};
    /** Single files (`cx.toml`, `cx.lock`, `build.cmake`). */
    std::vector<std::filesystem::path> files = {};
    /** `[[generate]]` inputs: (package root, glob relative to it). */
    std::vector<std::pair<std::filesystem::path, std::string>> globs = {};
};

/**
 * @brief The files of some packages that a build depends on.
 *
 * `src/`, `include/`, `tests/`, `examples/`, `benches/` and `fuzz/`, `cx.toml`,
 * `build.cmake` and `[[generate]]` inputs of each package, and the root's `cx.toml`
 * and `cx.lock`. Never `target/` or `.git/`.
 *
 * @param packages The packages (a workspace's members)
 * @param root The project root (the workspace's, else the package's)
 * @return The spec
 */
Spec spec_for(const std::vector<const Manifest*>& packages, const std::filesystem::path& root);

/** @brief When a file last changed, as far as polling can tell. */
struct Stamp {
    /** The modification time in the file clock's ticks (only compared, never converted). */
    std::int64_t mtime = 0;
    std::uintmax_t size = 0;

    bool operator==(const Stamp&) const = default;
};

using Snapshot = std::map<std::filesystem::path, Stamp>;

/**
 * @brief The current stamps of every watched file that exists.
 *
 * @param spec What to watch
 * @return The snapshot
 */
Snapshot snapshot(const Spec& spec);

/**
 * @brief The files added, removed or modified between two snapshots.
 *
 * @param before The earlier snapshot
 * @param after The later one
 * @return The changed files, sorted
 */
std::vector<std::filesystem::path> changes(const Snapshot& before, const Snapshot& after);

/** @brief Treats changes close together as one: ready once nothing changed for a while. */
class Debouncer {
public:
    using Clock = std::chrono::steady_clock;

    /**
     * @brief A debouncer.
     *
     * @param quiet How long nothing must change before the changes count
     */
    explicit Debouncer(std::chrono::milliseconds quiet) : quiet_(quiet) {}

    /**
     * @brief Records a change.
     *
     * @param now When it was seen
     */
    void change(Clock::time_point now) { last_ = now; }

    /**
     * @brief Whether there were changes, and none for the quiet time.
     *
     * @param now The current time
     * @return True when the changes should be acted on
     */
    [[nodiscard]] bool ready(Clock::time_point now) const { return last_ && now - *last_ >= quiet_; }

    /** @brief Forgets the changes (they were acted on). */
    void reset() { last_.reset(); }

    /** @brief Whether a change is waiting. */
    [[nodiscard]] bool pending() const { return last_.has_value(); }

private:
    std::chrono::milliseconds quiet_;
    std::optional<Clock::time_point> last_;
};

/**
 * @brief The commands `cx watch` runs, each as the arguments of a `cx` process.
 *
 * @param command The command given directly (`cx watch test parser`), possibly empty
 * @param exec The `-x` options (`-x 'cx fmt' -x 'cx test'`), split on spaces
 * @return The commands (`check` when none is given), or an error when both kinds are
 */
Result<std::vector<std::vector<std::string>>> commands(const std::vector<std::string>& command,
                                                       const std::vector<std::string>& exec);

} // namespace cx::watch
