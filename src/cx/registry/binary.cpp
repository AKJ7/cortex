/**
 * @file binary.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Choosing, downloading and unpacking prebuilt binaries.
 */
#include "cx/registry/binary.hpp"

#include "cx/buildsys/provision.hpp"
#include "cx/config/config.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/zip.hpp"
#include "cx/project/cfg.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <format>

namespace cx::registry {

namespace {

/** The bytes at a location: an http(s) URL (through the index, for its token), a file:// URL or a path. */
Result<std::string> read_location(const Index& index, const std::string& location) {
    if (http::is_http_url(location)) {
        return index.request(location).and_then(http::get).and_then(
            [&](const http::Response& response) -> Result<std::string> {
                if (!response.ok()) {
                    return std::unexpected(index.status_error(response.status, location));
                }
                return response.body;
            });
    }
    return fs::read_file(file_url_path(location).value_or(std::filesystem::path{location}));
}

} // namespace

Machine this_machine() {
    const auto host = cfg::host();
    return {.platform = std::string{provision::host_platform().value_or("")}, .arch = host.arch, .os = host.os};
}

std::optional<IndexBinary> pick_binary(const std::vector<IndexBinary>& binaries, const Machine& machine) {
    if (!machine.platform.empty()) {
        const auto exact = std::ranges::find(binaries, machine.platform, &IndexBinary::platform);
        if (exact != binaries.end()) {
            return *exact;
        }
    }
    std::optional<IndexBinary> out;
    for (const auto& binary : binaries) {
        if (binary.platform == machine.platform) {
            continue;
        }
        const auto target = cfg::from_triple(binary.platform);
        if (target.arch != machine.arch || target.os != machine.os) {
            continue;
        }
        // On Linux, a static (musl) program runs on any distribution: it goes first.
        if (!out || (target.env == "musl" && cfg::from_triple(out->platform).env != "musl")) {
            out = binary;
        }
    }
    return out;
}

Result<std::vector<std::filesystem::path>> unpack_binary(const Index& index, const IndexBinary& binary,
                                                         const std::filesystem::path& dir) {
    const auto location = index.binary_location(binary);
    return read_location(index, location)
        .and_then([&](const std::string& bytes) -> Result<std::string> {
            const auto actual = "sha256:" + sha256_hex(bytes);
            if (actual != binary.checksum) {
                return fail("the prebuilt binary `{}` has checksum {}, but the index says {}", location, actual,
                            binary.checksum);
            }
            return bytes;
        })
        .and_then([&](const std::string& bytes) {
            return fs::remove_all(dir).and_then([&](std::uintmax_t) -> Result<void> {
                // cx dist writes zip archives for Windows, .tar.gz files for everything else.
                const auto limits = config::current().archive_limits();
                if (bytes.starts_with("PK")) {
                    return zip::extract(bytes, dir, limits);
                }
                return archive::extract_tar_gz(bytes, dir, {.limits = limits});
            });
        })
        .and_then([&]() { return fs::list_files(dir, true); })
        .and_then([&](const std::vector<std::filesystem::path>& files) -> Result<std::vector<std::filesystem::path>> {
            std::vector<std::filesystem::path> out;
            for (const auto& name : binary.bins) {
                const auto matches = [&](const std::filesystem::path& file) {
                    const auto filename = file.filename().string();
                    return filename == name || filename == name + ".exe";
                };
                auto found = std::ranges::find_if(files, [&](const std::filesystem::path& file) {
                    return matches(file) && file.parent_path().filename() == "bin";
                });
                if (found == files.end()) {
                    found = std::ranges::find_if(files, matches);
                }
                if (found == files.end()) {
                    return fail("the prebuilt binary `{}` has no program `{}`", location, name);
                }
                std::error_code ec;
                std::filesystem::permissions(*found,
                                             std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec |
                                                 std::filesystem::perms::others_exec,
                                             std::filesystem::perm_options::add, ec);
                out.push_back(*found);
            }
            return out;
        });
}

} // namespace cx::registry
