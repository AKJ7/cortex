/**
 * @file script.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading, editing and preparing single-file programs.
 */
#include "cx/project/script.hpp"

#include "cx/formats/toml.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::script {
namespace {

using std::filesystem::path;

constexpr std::string_view kOpen = "// /// cx";
constexpr std::string_view kClose = "// ///";
constexpr std::array kExtensions{".c", ".cc", ".cpp", ".cxx", ".c++"};

/// The lines of a text, without their line endings (a final newline adds no line).
std::vector<std::string_view> lines_of(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const auto newline = text.find('\n');
        auto line = text.substr(0, newline);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        out.push_back(line);
        text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
    }
    return out;
}

std::string_view trim_right(std::string_view s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

/// The manifest text with the defaults a script's file implies: `name` from its stem, and
/// `language = "c"` for a `.c` file.
Result<std::string> with_defaults(const std::string& text, const path& file) {
    return toml::parse(text, "the embedded manifest").and_then([&](const toml::Table& doc) -> Result<std::string> {
        for (const auto& [key, value] : doc) {
            if (key != "package" && key != "dependencies" && key != "features" && key != "build" && key != "profile") {
                return fail("`[{}]` can't be in a script's manifest: only [package], [dependencies], [features], "
                            "[build] and [profile.*] can; make it a package with `cx new` for more",
                            key);
            }
        }
        const auto* package = toml::find(doc, "package");
        const bool has_package = package != nullptr && package->is_table();
        std::string defaults;
        if (!has_package || toml::find(package->as_table(), "name") == nullptr) {
            defaults += std::format("name = {}\n", toml::quote(package_name(file)));
        }
        if (file.extension() == ".c" && (!has_package || toml::find(package->as_table(), "language") == nullptr)) {
            defaults += "language = \"c\"\n";
        }
        if (defaults.empty()) {
            return text;
        }
        if (!has_package) {
            return std::format("[package]\n{}\n{}", defaults, text);
        }
        // After the [package] header line.
        std::string out;
        bool inserted = false;
        for (const auto line : lines_of(text)) {
            out += std::string{line} + "\n";
            if (!inserted && trim_right(line) == "[package]") {
                out += defaults;
                inserted = true;
            }
        }
        if (!inserted) {
            return fail("write `[package]` as a table header in a script's manifest, so cx can add its defaults");
        }
        return out;
    });
}

} // namespace

Result<std::optional<Block>> find_block(std::string_view source) {
    const auto lines = lines_of(source);
    std::optional<Block> block;
    std::optional<std::size_t> open;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto line = trim_right(lines[i]);
        if (!open) {
            if (line == kOpen) {
                if (block) {
                    return fail("line {} starts a second embedded manifest (the first is at line {}); merge them",
                                i + 1, block->begin + 1);
                }
                open = i;
                block = Block{.begin = i, .end = i, .toml = ""};
            }
            continue;
        }
        if (line == kClose) {
            block->end = i;
            open.reset();
            continue;
        }
        if (line == "//") {
            block->toml += "\n";
        } else if (line.starts_with("// ")) {
            block->toml += std::string{line.substr(3)} + "\n";
        } else {
            return fail("line {} is inside the embedded manifest (from line {}), but doesn't start with `// `; end the "
                        "manifest with a `// ///` line",
                        i + 1, *open + 1);
        }
    }
    if (open) {
        return fail("the embedded manifest at line {} has no end; add a `// ///` line after it", *open + 1);
    }
    return block;
}

std::string replace_block(std::string_view source, const std::optional<Block>& block, std::string_view toml) {
    std::string text{kOpen};
    text += "\n";
    for (const auto line : lines_of(toml)) {
        text += line.empty() ? std::string{"//\n"} : std::format("// {}\n", line);
    }
    text += std::string{kClose} + "\n";
    const auto lines = lines_of(source);
    std::string out;
    const std::size_t insert_at = block ? block->begin : (!lines.empty() && lines[0].starts_with("#!") ? 1 : 0);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i == insert_at) {
            out += text;
        }
        if (block && i >= block->begin && i <= block->end) {
            continue;
        }
        out += std::string{lines[i]} + "\n";
    }
    if (insert_at >= lines.size()) {
        out += text;
    }
    return out;
}

bool is_script(std::string_view argument) {
    const path file{std::string{argument}};
    return std::ranges::contains(kExtensions, file.extension().string()) && fs::is_regular_file(file);
}

Result<path> build_dir(const path& file) {
    return fs::cache_dir().transform([&](const path& cache) {
        return cache / "scripts" /
               std::format("{}-{}", package_name(file), fs::hex(fs::fnv1a(file.generic_string())).substr(0, 12));
    });
}

std::string package_name(const path& file) {
    std::string name;
    for (const char c : file.stem().string()) {
        const bool ok =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        name += ok ? c : '-';
    }
    if (name.empty() || !((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= 'A' && name[0] <= 'Z'))) {
        name = "s-" + name;
    }
    return name;
}

Result<Manifest> parse(std::string_view source, const path& file, const path& root) {
    return find_block(source)
        .and_then(
            [&](const std::optional<Block>& block) { return with_defaults(block ? block->toml : std::string{}, file); })
        .and_then([&](const std::string& text) { return parse_manifest(text, file.parent_path()); })
        .transform([&](Manifest m) {
            // Paths stay relative to the script's directory, while the package lives in `root`.
            for (auto& dir : m.build.include_dirs) {
                dir = (file.parent_path() / dir).lexically_normal().generic_string();
            }
            for (auto& header : m.build.precompiled_headers) {
                if (!header.starts_with('<')) {
                    header = (file.parent_path() / header).lexically_normal().generic_string();
                }
            }
            m.root = root;
            return m;
        })
        .transform_error(context(std::format("in the manifest embedded in `{}`", file.string())));
}

std::string compiled_source(std::string_view source, const path& file) {
    std::string escaped;
    for (const char c : file.generic_string()) {
        if (c == '\\' || c == '"') {
            escaped += '\\';
        }
        escaped += c;
    }
    std::string out = std::format("#line 1 \"{}\"\n", escaped);
    if (source.starts_with("#!")) {
        // `#!` isn't C or C++; an empty line keeps the line numbers.
        const auto newline = source.find('\n');
        source.remove_prefix(newline == std::string_view::npos ? source.size() : newline);
    }
    out += source;
    return out;
}

Result<Prepared> prepare(const path& file) {
    return fs::weakly_canonical(file).and_then([](const path& absolute) -> Result<Prepared> {
        auto source = fs::read_file(absolute);
        if (!source) {
            return forward_error(source);
        }
        auto dir = build_dir(absolute);
        if (!dir) {
            return forward_error(dir);
        }
        auto manifest = parse(*source, absolute, *dir);
        if (!manifest) {
            return forward_error(manifest);
        }
        auto block = find_block(*source); // it parsed, so this does too
        const auto toml = block && *block ? (*block)->toml : std::string{};
        const auto extension = absolute.extension().string();
        for (const auto* other : kExtensions) {
            if (other != extension) {
                (void)fs::remove_file(*dir / "src" / ("main" + std::string{other}));
            }
        }
        auto written = fs::write_if_changed(*dir / "src" / ("main" + extension), compiled_source(*source, absolute))
                           .and_then([&](bool) {
                               return fs::write_if_changed(
                                   *dir / "cx.toml",
                                   std::format("# A copy of the manifest embedded in {}: cx builds from that one.\n{}",
                                               absolute.string(), toml));
                           });
        if (!written) {
            return forward_error(written);
        }
        Prepared out{.manifest = std::move(*manifest), .file = absolute, .lockfile = absolute.string() + ".lock"};
        if (fs::is_regular_file(out.lockfile)) {
            auto lock = fs::read_file(out.lockfile).and_then([&](const std::string& text) {
                return fs::write_if_changed(*dir / std::string{kLockfileName}, text);
            });
            if (!lock) {
                return forward_error(lock);
            }
        }
        return out;
    });
}

} // namespace cx::script
