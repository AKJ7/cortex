/**
 * @file test_lock.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for the locks between cx processes.
 */
#include "test.hpp"

#include "cx/support/fs.hpp"
#include "cx/support/lock.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using namespace cx;

namespace {

std::filesystem::path scratch() {
    std::error_code ec;
    return std::filesystem::temp_directory_path(ec) / std::format("cx-test-lock-{:x}", std::random_device{}());
}

} // namespace

TEST_CASE("lock: the second one waits for the first") {
    const auto dir = scratch();
    const auto file = dir / "locks" / "a.lock"; // its directory is created
    std::atomic<bool> released = false;
    std::atomic<bool> early = false;
    std::atomic<bool> waited = false;
    std::thread second; // not std::jthread: Apple's libc++ has none
    {
        auto first = FileLock::acquire(file, "the test");
        REQUIRE_OK(first);
        CHECK(!first->waited());
        // Another file isn't affected.
        CHECK_OK(FileLock::acquire(dir / "locks" / "b.lock", "another test"));
        second = std::thread{[&] {
            const auto lock = FileLock::acquire(file, "the test");
            early = !released;
            waited = lock && lock->waited();
        }};
        std::this_thread::sleep_for(std::chrono::milliseconds{200});
        released = true;
        // Moving a lock keeps it; destroying the last owner releases it.
        std::optional<FileLock> moved{std::move(*first)};
        moved.reset();
    }
    second.join();
    CHECK(!early);
    CHECK(waited);
    const auto again = FileLock::acquire(file, "the test");
    REQUIRE_OK(again);
    CHECK(!again->waited());
    (void)fs::remove_all(dir);
}

TEST_CASE("fs: write_file from several threads leaves one whole file") {
    const auto dir = scratch();
    const auto file = dir / "shared.txt";
    std::atomic<int> failures = 0;
    {
        std::vector<std::thread> writers;
        for (int i = 0; i < 4; ++i) {
            writers.emplace_back([&, i] {
                for (int n = 0; n < 50; ++n) {
                    failures += fs::write_file(file, std::string(1000, static_cast<char>('a' + i))) ? 0 : 1;
                }
            });
        }
        for (auto& writer : writers) {
            writer.join();
        }
    }
    CHECK_EQ(failures.load(), 0);
    const auto text = fs::read_file(file);
    REQUIRE_OK(text);
    CHECK_EQ(*text, std::string(1000, text->empty() ? '?' : text->front()));
    const auto files = fs::list_files(dir, true);
    REQUIRE_OK(files);
    CHECK_EQ(files->size(), 1u); // no temporary files left
    (void)fs::remove_all(dir);
}
