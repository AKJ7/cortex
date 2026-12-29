/**
 * @file test_fuzz_corpus.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Runs every checked-in fuzz input through its fuzz target, with any compiler and without libFuzzer.
 */
#include "../../fuzz/targets.hpp"
#include "test.hpp"

#include "cx/support/fs.hpp"

#include <filesystem>
#include <string>
#include <system_error>

using namespace cx;

TEST_CASE("fuzz: the checked-in inputs of every target") {
    const auto root = std::filesystem::path{__FILE__}.parent_path().parent_path().parent_path() / "fuzz";
    for (const auto& target : fuzz::kTargets) {
        CHECK(fs::exists(root / (std::string{target.name} + ".cpp")));
        std::size_t inputs = 0;
        std::error_code ec;
        for (const auto& entry : std::filesystem::directory_iterator{root / "corpus" / target.name, ec}) {
            const auto data = fs::read_file(entry.path());
            REQUIRE_OK(data);
            target.run(*data); // aborts when it breaks a promise
            ++inputs;
        }
        CHECK(inputs > 0);
    }
}
