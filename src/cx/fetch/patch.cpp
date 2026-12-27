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

namespace cx::patch {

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
        out.push_back("sha256:" + sha256_hex(*text));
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
                   .and_then([&](const std::string& text) { return diff::parse(text, written); })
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
