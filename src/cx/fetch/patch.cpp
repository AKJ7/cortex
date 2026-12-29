/**
 * @file patch.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Patched copies of dependencies' sources in `<cache>/patched/`.
 */
#include "cx/fetch/patch.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/formats/diff.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <format>
#include <string_view>
#include <utility>

namespace cx::patch {
namespace {

/// The text with LF line ends if every line ends with CRLF, as git's `core.autocrlf` (the default on
/// Windows) checks a patch out. A diff of CRLF files keeps LF in its headers, so it stays as it is.
std::string without_autocrlf(std::string text) {
    std::string out;
    out.reserve(text.size());
    std::string_view rest = text;
    while (!rest.empty()) {
        const auto end = rest.find('\n');
        if (end == std::string_view::npos) {
            out += rest;
            break;
        }
        if (end == 0 || rest[end - 1] != '\r') {
            return text;
        }
        out += rest.substr(0, end - 1);
        out += '\n';
        rest.remove_prefix(end + 1);
    }
    return out;
}

/// Whether the file a patch changes has CRLF line ends itself.
bool changes_crlf_file(const diff::FilePatch& file, const std::filesystem::path& root) {
    if (!file.old_path) {
        return false;
    }
    auto old_side = file;
    old_side.new_path = old_side.old_path;
    return diff::target_path(old_side, root)
        .and_then([&](const std::string& target) { return fs::read_file(root / target); })
        .transform([](const std::string& text) { return text.contains("\r\n"); })
        .value_or(false);
}

/// The patches of `text`: with LF line ends after a CRLF checkout, except for files that have CRLF themselves.
Result<std::vector<diff::FilePatch>> parse(const std::string& text, std::string_view written,
                                           const std::filesystem::path& root) {
    auto as_written = diff::parse(text, written).transform_error(in_source(written, text));
    const auto normalized = without_autocrlf(text);
    if (!as_written || normalized == text) {
        return as_written;
    }
    return diff::parse(normalized, written)
        .transform_error(in_source(written, normalized))
        .transform([&](std::vector<diff::FilePatch> files) {
            for (std::size_t i = 0; i < files.size() && i < as_written->size(); ++i) {
                if (changes_crlf_file(files[i], root)) {
                    files[i] = std::move((*as_written)[i]);
                }
            }
            return files;
        });
}

} // namespace

Result<std::vector<std::string>> hashes(const PatchSpec& spec) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < spec.files.size(); ++i) {
        if (!fs::is_regular_file(spec.files[i])) {
            return fail("`[patch.{}]`: the patch file `{}` doesn't exist", spec.name, spec.files_as_written[i]);
        }
        auto text = fs::read_file(spec.files[i]);
        if (!text) {
            return forward_error(text);
        }
        out.push_back("sha256:" + sha256_hex(without_autocrlf(std::move(*text))));
    }
    return out;
}

Result<std::filesystem::path> apply(const Request& request) {
    std::string key = std::format("{}\n{}\n{}\n", request.name, request.version, request.identity);
    for (const auto& hash : request.hashes) {
        key += hash + "\n";
    }
    auto cache = fs::cache_dir();
    if (!cache) {
        return forward_error(cache);
    }
    const auto dir = *cache / "patched" /
                     std::format("{}-{}-{}", package_file_name(request.name), request.version,
                                 fs::hex(fs::fnv1a(key)).substr(0, 12));
    cache::touch(dir);
    if (fs::exists(dir / ".cx-ok")) {
        return dir;
    }
    term::status("Patching", "{} v{} ({} {})", request.name, request.version, request.hashes.size(),
                 request.hashes.size() == 1 ? "patch" : "patches");
    // Made next to its final place, then renamed: a half-patched tree is never used.
    auto tmp = dir;
    tmp += ".tmp";
    const auto hint = std::format("the patch may be for another version of `{0}`, which is at {1} here (see `cx tree "
                                  "-i {0}`); update the patch, or pin `{0}` to the version it was written for",
                                  request.name, request.version);
    auto made = fs::copy_tree(request.source, tmp);
    for (std::size_t i = 0; made && i < request.spec.files.size(); ++i) {
        const auto& written = request.spec.files_as_written[i];
        made = fs::read_file(request.spec.files[i])
                   .and_then([&](const std::string& text) { return parse(text, written, tmp); })
                   .and_then([&](const std::vector<diff::FilePatch>& files) -> Result<void> {
                       for (const auto& file : files) {
                           auto target = diff::target_path(file, tmp);
                           if (!target) {
                               return std::unexpected(
                                   std::move(target).error().with_context(std::format("`{}`", written)));
                           }
                           if (*target == kManifestName) {
                               return fail("`{}` changes `cx.toml` of `{}`, which a patch can't: dependencies are "
                                           "resolved before patches apply. Use `[patch.{}] git` or `path` with a "
                                           "fork instead",
                                           written, request.name, request.name);
                           }
                       }
                       return diff::apply_to(files, tmp, written).transform_error([&](Error error) {
                           return Error{std::format("{}\nhelp: {}", error.message(), hint)};
                       });
                   })
                   .transform_error(context(std::format("could not patch `{}` {}", request.name, request.version)));
    }
    if (made) {
        made = fs::write_file(tmp / ".cx-ok", key)
                   .and_then([&] { return fs::remove_all(dir); })
                   .and_then([&](std::uintmax_t) { return fs::rename(tmp, dir); });
    }
    if (!made) {
        (void)fs::remove_all(tmp);
        return forward_error(made);
    }
    return dir;
}

} // namespace cx::patch
