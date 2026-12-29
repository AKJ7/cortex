/**
 * @file test_install.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Tests for `cx install`'s file lists: reading CMake's install manifests.
 */
#include "test.hpp"

#include "cx/buildsys/install.hpp"

#include <string>
#include <vector>

using namespace cx;

TEST_CASE("install: CMake's install manifest, with LF and CRLF line ends") {
    const std::vector<std::string> expected{"include/a/a.hpp", "lib/liba.a"};
    CHECK(install::manifest_files("/prefix/lib/liba.a\n/prefix/include/a/a.hpp", "/prefix") == expected);
    // On Windows every line but the last ends with CRLF.
    CHECK(install::manifest_files("/prefix/lib/liba.a\r\n/prefix/include/a/a.hpp", "/prefix") == expected);
    CHECK(install::manifest_files("/prefix/lib/liba.a\r\n/prefix/include/a/a.hpp\r\n", "/prefix") == expected);
}

TEST_CASE("install: a file outside the prefix keeps its absolute path") {
    CHECK(install::manifest_files("/etc/a.conf\r\n", "/prefix") == std::vector<std::string>{"/etc/a.conf"});
}
