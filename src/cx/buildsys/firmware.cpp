/**
 * @file firmware.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Firmware settings, linker scripts from dependencies, the freestanding check and ELF sizes.
 */
#include "cx/buildsys/firmware.hpp"

#include "cx/support/fs.hpp"

#include <algorithm>
#include <cstddef>
#include <format>

namespace cx::firmware {
namespace {

using std::filesystem::path;

/// A little- or big-endian unsigned number of `size` bytes at `offset`, if the bytes are there.
std::optional<std::uint64_t> read(std::string_view bytes, std::size_t offset, std::size_t size, bool big) {
    if (offset > bytes.size() || size > bytes.size() - offset) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < size; ++i) {
        const auto byte = static_cast<std::uint8_t>(bytes[offset + (big ? i : size - 1 - i)]);
        value = (value << 8) | byte;
    }
    return value;
}

std::string list(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "" : ";") + item;
    }
    return out;
}

} // namespace

Result<path> resolve_linker_script(std::string_view text, const path& root, const Resolution& resolution) {
    path file;
    if (text.starts_with("{pkg:")) {
        const auto close = text.find('}');
        if (close == std::string_view::npos) {
            return fail("`linker-script = \"{}\"`: write a dependency's file as `{{pkg:<name>}}/<path>`", text);
        }
        const auto name = text.substr(5, close - 5);
        const auto* pkg = resolution.find(name);
        if (pkg == nullptr || pkg->source_dir.empty()) {
            return fail("`linker-script = \"{}\"` names the package `{}`, which is not a dependency of this build; add "
                        "it to `[dependencies]`",
                        text, name);
        }
        auto rest = text.substr(close + 1);
        while (rest.starts_with('/') || rest.starts_with('\\')) {
            rest.remove_prefix(1);
        }
        file = (pkg->source_dir / path{std::string{rest}}).lexically_normal();
    } else {
        const path given{std::string{text}};
        file = (given.is_absolute() ? given : root / given).lexically_normal();
    }
    if (!fs::is_regular_file(file)) {
        return fail("the linker script `{}` (`linker-script = \"{}\"`) doesn't exist", file.string(), text);
    }
    return file;
}

Result<Settings> settings_for(const Manifest& root, const cfg::Platform& platform, const Resolution& resolution) {
    Settings out;
    std::optional<std::string> freestanding_key;
    std::optional<std::string> script_key;
    std::optional<std::string> formats_key;
    std::optional<std::string> script_text;
    // Each key may be set by one applying section, or by several that agree.
    const auto conflict = [](std::string_view what, const std::string& a, const std::string& b) {
        return fail("`{}` is set differently in `[target.{}.build]` and `[target.{}.build]`, which both apply; set it "
                    "in one of them",
                    what, a, b);
    };
    for (const auto& spec : root.target_builds) {
        if (!cfg::applies(spec.key, platform)) {
            continue;
        }
        if (spec.freestanding) {
            if (freestanding_key && out.freestanding != *spec.freestanding) {
                return conflict("freestanding", *freestanding_key, spec.key);
            }
            out.freestanding = *spec.freestanding;
            freestanding_key = spec.key;
        }
        if (spec.linker_script) {
            if (script_key && script_text != spec.linker_script) {
                return conflict("linker-script", *script_key, spec.key);
            }
            script_text = spec.linker_script;
            script_key = spec.key;
        }
        if (spec.binary_formats) {
            if (formats_key && out.binary_formats != *spec.binary_formats) {
                return conflict("binary-formats", *formats_key, spec.key);
            }
            out.binary_formats = *spec.binary_formats;
            formats_key = spec.key;
        }
    }
    if (script_text) {
        auto file = resolve_linker_script(*script_text, root.root, resolution);
        if (!file) {
            return forward_error(file);
        }
        out.linker_script = std::move(*file);
    }
    return out;
}

bool boots_kernel(const std::vector<std::string>& runner) {
    return !runner.empty() && path{runner.front()}.filename().string().starts_with("qemu-system-") &&
           runner.back() == "-kernel";
}

std::vector<std::string> run_command(const std::vector<std::string>& runner, const std::string& program,
                                     const std::vector<std::string>& args) {
    auto argv = runner;
    argv.push_back(program);
    if (!boots_kernel(runner)) {
        argv.insert(argv.end(), args.begin(), args.end());
    } else if (!args.empty()) {
        std::string line;
        for (const auto& arg : args) {
            line += (line.empty() ? "" : " ") + arg;
        }
        argv.insert(argv.end(), {"-append", line});
    }
    return argv;
}

bool is_freestanding(const Manifest& root, const cfg::Platform& platform) {
    return std::ranges::any_of(root.target_builds, [&](const TargetBuildSpec& spec) {
        return spec.freestanding.value_or(false) && cfg::applies(spec.key, platform);
    });
}

std::vector<std::string> cmake_args(const Settings& settings) {
    // The ELF program is always there; only the other formats need a step.
    std::vector<std::string> images;
    for (const auto& f : settings.binary_formats) {
        if (f != "elf") {
            images.push_back(f);
        }
    }
    return {std::format("-DCX_FREESTANDING={}", settings.freestanding ? "ON" : "OFF"),
            "-DCX_LINKER_SCRIPT=" + (settings.linker_script ? settings.linker_script->generic_string() : std::string{}),
            "-DCX_BINARY_FORMATS=" + list(images)};
}

Result<void> check_freestanding(const Resolution& resolution) {
    for (const auto& pkg : resolution.packages) {
        if (pkg.kind != ResolvedPackage::Kind::Native || !pkg.manifest || pkg.manifest->freestanding ||
            std::ranges::contains(resolution.root.workspace_members, pkg.name)) {
            continue;
        }
        return fail("this build is freestanding (`freestanding = true` in `[target.<...>.build]`), but the dependency "
                    "`{}` doesn't say it works without a hosted C or C++ library; if it does, add "
                    "`freestanding = true` to the `[package]` of its cx.toml",
                    pkg.name);
    }
    return {};
}

Result<Size> elf_size(std::string_view bytes) {
    if (!bytes.starts_with("\x7f"
                           "ELF") ||
        bytes.size() < 64) {
        return fail("not an ELF file");
    }
    const bool is64 = bytes[4] == 2;
    const bool big = bytes[5] == 2;
    const auto shoff = read(bytes, is64 ? 0x28 : 0x20, is64 ? 8 : 4, big);
    const auto shentsize = read(bytes, is64 ? 0x3A : 0x2E, 2, big);
    const auto shnum = read(bytes, is64 ? 0x3C : 0x30, 2, big);
    if (!shoff || !shentsize || !shnum) {
        return fail("the ELF file is truncated");
    }
    constexpr std::uint64_t kWrite = 0x1;
    constexpr std::uint64_t kAlloc = 0x2;
    constexpr std::uint64_t kNoBits = 8;
    Size out;
    for (std::uint64_t i = 0; i < *shnum; ++i) {
        const auto base = static_cast<std::size_t>(*shoff + i * *shentsize);
        const auto type = read(bytes, base + 4, 4, big);
        const auto flags = read(bytes, base + 8, is64 ? 8 : 4, big);
        const auto size = read(bytes, base + (is64 ? 0x20 : 0x14), is64 ? 8 : 4, big);
        if (!type || !flags || !size) {
            return fail("the ELF file's section headers are truncated");
        }
        if ((*flags & kAlloc) == 0) {
            continue;
        }
        if (*type == kNoBits) {
            out.bss += *size;
        } else if ((*flags & kWrite) != 0) {
            out.data += *size;
        } else {
            out.text += *size;
        }
    }
    return out;
}

} // namespace cx::firmware
