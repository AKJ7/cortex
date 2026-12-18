/**
 * @file scaffold.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The files `cx new` and `cx init` write.
 */
#include "cx/project/scaffold.hpp"

#include "cx/fetch/git.hpp"
#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace cx {
namespace {

using Files = std::vector<std::pair<std::filesystem::path, std::string>>;

/// Writes each file that does not exist yet.
Result<void> write_new(const Files& files) {
    for (const auto& [path, content] : files) {
        if (fs::exists(path)) {
            continue;
        }
        if (auto written = fs::write_file(path, content); !written) {
            return written;
        }
    }
    return {};
}

std::string upper(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

std::string manifest_text(const ScaffoldOptions& o, int standard) {
    const auto authors = o.author ? std::format("authors = [{}]\n", author_toml(*o.author)) : std::string{};
    return std::format(R"([package]
name = {}
version = "0.1.0"
{}language = "{}"
standard = {}
{}cx-version = "{}"

[dependencies]
# fmt = {{ git = "https://github.com/fmtlib/fmt", tag = "11.1.4" }}
# mylib = {{ path = "../mylib" }}
# zlib = {{ system = "ZLIB" }}
)",
                       toml::quote(o.name), authors, to_string(o.language), standard,
                       o.modules ? "import-std = true\n" : "", cx_version_text(running_cx_version()));
}

/// `--modules`: a module interface in `src/` (the library) and `import std;` everywhere.
Files module_files(const std::filesystem::path& dir, const ScaffoldOptions& o) {
    const auto id = to_identifier(o.name);
    Files files;
    if (o.library) {
        files.emplace_back(dir / "src" / (id + ".cppm"), std::format(R"(export module {0};

import std;

export namespace {0} {{

int add(int a, int b) {{
    return a + b;
}}

}} // namespace {0}
)",
                                                                     id));
        files.emplace_back(dir / "tests" / ("test_" + id + ".cpp"), std::format(R"(import std;
import {0};

int main() {{
    if ({0}::add(2, 2) != 4) {{
        std::println(std::cerr, "add(2, 2) != 4"); // stderr is a macro, which modules don't export
        return 1;
    }}
    return 0;
}}
)",
                                                                                id));
        return files;
    }
    files.emplace_back(dir / "src" / (id + ".cppm"), std::format(R"(export module {0};

import std;

export namespace {0} {{

std::string greeting() {{
    return "Hello, world!";
}}

}} // namespace {0}
)",
                                                                 id));
    files.emplace_back(dir / "src" / "main.cpp", std::format(R"(import std;
import {0};

int main() {{
    std::println("{{}}", {0}::greeting());
}}
)",
                                                             id));
    return files;
}

Files cxx_files(const std::filesystem::path& dir, const ScaffoldOptions& o) {
    const auto id = to_identifier(o.name);
    if (o.modules) {
        return module_files(dir, o);
    }
    if (!o.library) {
        return {{dir / "src" / "main.cpp", R"(#include <print>

int main() {
    std::println("Hello, world!");
}
)"}};
    }
    return {
        {dir / "include" / o.name / (id + ".hpp"), std::format(R"(#pragma once

namespace {0} {{

int add(int a, int b);

}} // namespace {0}
)",
                                                                id)},
        {dir / "src" / (id + ".cpp"), std::format(R"(#include <{0}/{1}.hpp>

namespace {1} {{

int add(int a, int b) {{
    return a + b;
}}

}} // namespace {1}
)",
                                                   o.name, id)},
        {dir / "tests" / ("test_" + id + ".cpp"), std::format(R"(#include <{0}/{1}.hpp>

#include <cstdlib>
#include <print>

int main() {{
    if ({1}::add(2, 2) != 4) {{
        std::println(stderr, "add(2, 2) != 4");
        return EXIT_FAILURE;
    }}
    return EXIT_SUCCESS;
}}
)",
                                                              o.name, id)},
    };
}

Files c_files(const std::filesystem::path& dir, const ScaffoldOptions& o) {
    const auto id = to_identifier(o.name);
    if (!o.library) {
        return {{dir / "src" / "main.c", R"(#include <stdio.h>

int main(void) {
    printf("Hello, world!\n");
    return 0;
}
)"}};
    }
    const auto guard = upper(id) + "_H";
    return {
        {dir / "include" / o.name / (id + ".h"), std::format(R"(#ifndef {0}
#define {0}

#ifdef __cplusplus
extern "C" {{
#endif

int {1}_add(int a, int b);

#ifdef __cplusplus
}}
#endif

#endif /* {0} */
)",
                                                              guard, id)},
        {dir / "src" / (id + ".c"), std::format(R"(#include <{0}/{1}.h>

int {1}_add(int a, int b) {{
    return a + b;
}}
)",
                                                 o.name, id)},
        {dir / "tests" / ("test_" + id + ".c"), std::format(R"(#include <{0}/{1}.h>

#include <stdio.h>
#include <stdlib.h>

int main(void) {{
    if ({1}_add(2, 2) != 4) {{
        fprintf(stderr, "{1}_add(2, 2) != 4\n");
        return EXIT_FAILURE;
    }}
    return EXIT_SUCCESS;
}}
)",
                                                            o.name, id)},
    };
}

/// Makes sure `.gitignore` ignores build output and the editors' `compile_commands.json` link
///, appending what's missing to an existing file.
Result<void> ensure_gitignore(const std::filesystem::path& dir) {
    const auto gitignore = dir / ".gitignore";
    auto existing = fs::exists(gitignore) ? fs::read_file(gitignore) : Result<std::string>{""};
    return std::move(existing).and_then([&](std::string content) -> Result<void> {
        const auto before = content.size();
        const auto ensure = [&](std::string_view word, std::string_view line) {
            if (content.find(word) != std::string::npos) {
                return;
            }
            if (!content.empty() && content.back() != '\n') {
                content += '\n';
            }
            content += std::string{line} + '\n';
        };
        ensure("target", "/target");
        ensure("compile_commands.json", "/compile_commands.json");
        return content.size() == before ? Result<void>{} : fs::write_file(gitignore, content);
    });
}

} // namespace

Result<void> scaffold(const std::filesystem::path& dir, const ScaffoldOptions& options) {
    if (!is_valid_package_name(options.name)) {
        return fail("invalid package name `{}`: use letters, digits, `-` and `_`, starting with a letter",
                    options.name);
    }
    if (fs::exists(dir / kManifestName)) {
        return fail("`{}` already exists in `{}`", kManifestName, dir.string());
    }
    const int standard = options.standard.value_or(options.language == Language::Cxx ? 23 : 17);
    if (options.modules && (options.language != Language::Cxx || standard < 23)) {
        return fail("`--modules` creates a C++ package with `import std;`, which needs C++23 or newer{}",
                    options.language == Language::Cxx ? std::format(" (not `--std {}`)", standard) : " (not `--c`)");
    }

    return fs::create_directories(dir)
        .and_then([&] {
            // Decide before writing files: `git init` is skipped inside an existing repository.
            const bool create_repo = options.init_git && !git::inside_work_tree(dir);
            return write_new(options.language == Language::Cxx ? cxx_files(dir, options) : c_files(dir, options))
                .transform([&] {
                    if (create_repo) {
                        git::init_repository(dir);
                    }
                });
        })
        .and_then([&] { return ensure_gitignore(dir); })
        .and_then([&] { return fs::write_file(dir / kManifestName, manifest_text(options, standard)); });
}

Result<void> scaffold_files(const std::filesystem::path& dir, const std::vector<templates::File>& files,
                            bool init_git) {
    if (!std::ranges::contains(files, std::filesystem::path{kManifestName}, &templates::File::path)) {
        return fail("the template has no `{}` at its top level", kManifestName);
    }
    for (const auto& file : files) {
        if (fs::exists(dir / file.path)) {
            return fail("`{}` already exists; cx never overwrites files", (dir / file.path).string());
        }
    }
    return fs::create_directories(dir)
        .and_then([&]() -> Result<void> {
            const bool create_repo = init_git && !git::inside_work_tree(dir);
            for (const auto& file : files) {
                const auto target = dir / file.path;
                auto written = fs::create_directories(target.parent_path()).and_then([&] {
                    return fs::write_file(target, file.content);
                });
                if (!written) {
                    return written;
                }
                if (file.executable) {
                    std::error_code ignored;
                    std::filesystem::permissions(target,
                                                 std::filesystem::perms::owner_exec |
                                                     std::filesystem::perms::group_exec |
                                                     std::filesystem::perms::others_exec,
                                                 std::filesystem::perm_options::add, ignored);
                }
            }
            if (create_repo) {
                git::init_repository(dir);
            }
            return {};
        })
        .and_then([&] { return ensure_gitignore(dir); });
}

Result<void> scaffold_manifest(const std::filesystem::path& dir, std::string_view manifest, bool init_git) {
    if (fs::exists(dir / kManifestName)) {
        return fail("`{}` already exists in `{}`", kManifestName, dir.string());
    }
    if (init_git && !git::inside_work_tree(dir)) {
        git::init_repository(dir);
    }
    return ensure_gitignore(dir).and_then([&] { return fs::write_file(dir / kManifestName, manifest); });
}

} // namespace cx
