/**
 * @file targets.hpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief What each fuzz target does with one input.
 *
 * Every target is a function here, so that the unit tests can run the inputs of `fuzz/corpus/` through
 * the same code with any compiler (`tests/unit/test_fuzz_corpus.cpp`); `fuzz/<name>.cpp` hands it to
 * libFuzzer. A target may reject its input, but must not crash, and what it accepts must hold the
 * properties checked with `expect`.
 */
#pragma once

#include "cx/commands/index_tools.hpp"
#include "cx/formats/ar.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/diff.hpp"
#include "cx/formats/json.hpp"
#include "cx/formats/limits.hpp"
#include "cx/formats/spdx.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/xz.hpp"
#include "cx/formats/yaml.hpp"
#include "cx/formats/zip.hpp"
#include "cx/project/cfg.hpp"
#include "cx/registry/accounts.hpp"
#include "cx/registry/s3_storage.hpp"
#include "cx/registry/source_scan.hpp"
#include "cx/registry/server.hpp"
#include "cx/resolve/lockfile.hpp"
#include "cx/resolve/version_set.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <print>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

namespace cx::fuzz {

/**
 * @brief Aborts, which libFuzzer reports as a crash with its input, unless `condition` holds.
 *
 * @param condition What must hold
 * @param what What it means when it doesn't
 */
inline void expect(bool condition, std::string_view what) {
    if (!condition) {
        std::println(stderr, "fuzz: {}", what);
        std::abort();
    }
}

/** Small limits, so that the fuzzer spends its time on parsing, not on filling the disk. */
inline constexpr archive::Limits kLimits{.max_size = std::uint64_t{1} << 20, .max_entries = 200, .max_path = 512};

/**
 * @brief A directory to unpack into, inside another one that must stay empty otherwise.
 */
class Sandbox {
public:
    Sandbox() {
        std::random_device random;
        std::error_code ec;
        outer_ = std::filesystem::temp_directory_path(ec) / std::format("cx-fuzz-{:x}-{:x}", random(), random());
        expect(fs::create_directories(dest()).has_value(), "could not create a temporary directory");
    }
    ~Sandbox() { (void)fs::remove_all(outer_); }
    Sandbox(const Sandbox&) = delete;
    Sandbox& operator=(const Sandbox&) = delete;

    /** @brief The directory to unpack into. @return Its path */
    [[nodiscard]] std::filesystem::path dest() const { return outer_ / "a" / "dest"; }

    /** @brief Aborts if anything was written next to `dest()` or a link in it leads out. */
    void check() const {
        std::error_code ec;
        const auto only = [&](const std::filesystem::path& dir, std::string_view name) {
            for (const auto& entry : std::filesystem::directory_iterator{dir, ec}) {
                expect(entry.path().filename() == name, "a file was written outside the destination");
            }
        };
        only(outer_, "a");
        only(outer_ / "a", "dest");
        const auto root = std::filesystem::weakly_canonical(dest(), ec).generic_string();
        for (const auto& entry : std::filesystem::recursive_directory_iterator{dest(), ec}) {
            if (std::filesystem::is_symlink(entry.symlink_status(ec))) {
                const auto to = std::filesystem::weakly_canonical(entry.path(), ec);
                // A link to itself or in a circle resolves to nothing.
                expect(ec || to.generic_string().starts_with(root), "a symbolic link leads out of the destination");
                ec.clear();
            }
        }
    }

private:
    std::filesystem::path outer_;
};

inline void toml(std::string_view data) { (void)toml::parse(data); }

inline void json(std::string_view data) { (void)json::parse(data); }

inline void yaml(std::string_view data) { (void)yaml::parse(data); }

inline void tar(std::string_view data) {
    const Sandbox box;
    (void)archive::untar(data, box.dest(), {.limits = kLimits});
    box.check();
}

inline void gunzip(std::string_view data) {
    if (const auto out = archive::gunzip(data, kLimits)) {
        expect(out->size() <= kLimits.max_size, "gunzip passed its limit");
        const auto again = archive::gunzip(archive::gzip(*out));
        expect(again && *again == *out, "gzip and gunzip don't round-trip");
    }
    (void)zip::inflate(data, kLimits.max_size);
}

inline void xz(std::string_view data) {
    if (const auto out = xz::decompress(data, kLimits.max_size)) {
        expect(out->size() <= kLimits.max_size, "xz passed its limit");
    }
}

inline void zip(std::string_view data) {
    const Sandbox box;
    (void)zip::extract(data, box.dest(), kLimits);
    box.check();
}

inline void diff(std::string_view data) {
    const auto patches = diff::parse(data, "fuzz.patch");
    if (!patches) {
        return;
    }
    for (const auto& patch : *patches) {
        (void)diff::apply(patch, std::nullopt, "fuzz.patch");
        (void)diff::apply(patch, "one\ntwo\nthree\nfour\n", "fuzz.patch");
    }
    const Sandbox box;
    (void)fs::write_file(box.dest() / "file.txt", "one\ntwo\nthree\nfour\n");
    (void)diff::apply_to(*patches, box.dest(), "fuzz.patch");
    box.check();
}

inline void spdx(std::string_view data) {
    if (const auto parsed = spdx::parse(data)) {
        const auto text = spdx::to_string(**parsed);
        const auto again = spdx::parse(text);
        expect(again && spdx::to_string(**again) == text, "an SPDX expression's text doesn't round-trip");
    }
}

inline void cfg(std::string_view data) {
    if (const auto parsed = cfg::parse(data)) {
        (void)cfg::evaluate(*parsed, {});
    }
}

inline void requirement(std::string_view data) {
    if (const auto version = Version::parse(data)) {
        const auto again = Version::parse(version->to_string());
        expect(again && *again == *version, "a version doesn't round-trip");
    }
    if (const auto set = VersionSet::parse_requirement(data)) {
        const auto version = Version::parse("1.2.3");
        expect(version && set->contains(*version) != set->complement().contains(*version),
               "a version is both in a set and in its complement");
    }
}

inline void lockfile(std::string_view data) {
    // Version 1 lockfiles may lack versions; version 2, the only one cx writes, may not.
    if (const auto lock = parse_lockfile_text(data);
        lock && std::ranges::none_of(lock->packages, &std::string::empty, &LockedPackage::version)) {
        const auto text = serialize_lockfile(*lock);
        const auto again = parse_lockfile_text(text);
        expect(again && serialize_lockfile(*again) == text, "a lockfile doesn't round-trip");
    }
    (void)parse_conflicted_lockfile(data);
}

inline void request(std::string_view data) {
    if (const auto head = registry::server::parse_head(data)) {
        (void)registry::server::query_param(head->query, "q");
        (void)head->header("content-length");
        (void)registry::accounts::cookie(head->header("cookie").value_or(""), "cx_session");
    }
}

inline void s3_listing(std::string_view data) { (void)registry::parse_s3_listing(data); }

inline void ar(std::string_view data) { (void)cx::ar::symbols(data); }

inline void source_scan(std::string_view data) {
    (void)registry::recognize_license(data);
    (void)index_tools::undefined_symbols(data);
    const Sandbox box;
    if (fs::write_file(box.dest() / "CMakeLists.txt", data)) {
        (void)registry::scan_cmake(box.dest(), "x");
    }
}

/** @brief A fuzz target: the name of its file and corpus, and what it runs. */
struct Target {
    std::string_view name;
    void (*run)(std::string_view data);
};

inline constexpr std::array kTargets{
    Target{"toml", toml},
    Target{"json", json},
    Target{"yaml", yaml},
    Target{"tar", tar},
    Target{"gunzip", gunzip},
    Target{"xz", xz},
    Target{"zip", zip},
    Target{"diff", diff},
    Target{"spdx", spdx},
    Target{"cfg", cfg},
    Target{"requirement", requirement},
    Target{"lockfile", lockfile},
    Target{"request", request},
    Target{"s3_listing", s3_listing},
    Target{"ar", ar},
    Target{"source_scan", source_scan},
};

} // namespace cx::fuzz

/** Defines libFuzzer's entry point for the target `name`. */
#define CX_FUZZ_TARGET(name)                                                                                           \
    extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {                                \
        cx::fuzz::name(std::string_view{reinterpret_cast<const char*>(data), size});                                   \
        return 0;                                                                                                      \
    }
