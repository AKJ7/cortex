#include "cx/commands/vendor.hpp"

#include "cx/commands/discover.hpp"
#include "cx/config/config.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/registry/index.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <format>
#include <algorithm>

namespace cx::vendor {
namespace {

using std::filesystem::path;

constexpr std::string_view kMarker = "# Written by `cx vendor`.";

/// Every regular file below `dir`, relative and `/`-separated, without .git/ and
/// cx's own marker files.
Result<std::vector<std::string>> files_of(const path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it{dir, ec};
    for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        const auto name = it->path().filename().string();
        if (it->is_directory(ec) && name == ".git") {
            it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec)) {
            continue;
        }
        const auto relative = it->path().lexically_relative(dir).generic_string();
        if (relative == ".cx-ok" || relative == kChecksumFile) {
            continue;
        }
        out.push_back(relative);
    }
    if (ec) {
        return fail("could not list the files of `{}`: {}", dir.string(), ec.message());
    }
    std::ranges::sort(out);
    return out;
}

/// Copies a package's sources and writes its .cx-checksum.toml.
Result<void> copy_package(const ResolvedPackage& pkg, const LockedPackage* locked, const path& dest) {
    return files_of(pkg.source_dir).and_then([&](const std::vector<std::string>& files) -> Result<void> {
        std::string checksums = std::format("# Written by `cx vendor`: the SHA-256 of every file of `{}`.\n",
                                            pkg.name);
        checksums += std::format("package = {}\nversion = {}\n", toml::quote(pkg.name),
                                 toml::quote(pkg.version ? pkg.version->to_string() : ""));
        if (locked != nullptr) {
            checksums += std::format("source = {}\n", toml::quote(locked->source));
        }
        if (pkg.commit) {
            checksums += std::format("commit = {}\n", toml::quote(*pkg.commit));
        }
        checksums += "\n[files]\n";
        for (const auto& file : files) {
            auto content = fs::read_file(pkg.source_dir / file);
            if (!content) {
                return forward_error(content);
            }
            if (auto written = fs::write_file(dest / file, *content); !written) {
                return written;
            }
            checksums += std::format("{} = \"{}\"\n", toml::quote(file), sha256_hex(*content));
        }
        return fs::write_file(dest / kChecksumFile, checksums);
    });
}

} // namespace

path registry_dir(const path& vendor, std::string_view name, const std::string& version) {
    return vendor / std::format("{}-{}", package_file_name(name), version);
}

path git_dir(const path& vendor, std::string_view name, std::string_view commit) {
    return vendor / std::format("{}-{}", package_file_name(name), commit.substr(0, 12));
}

Result<std::size_t> write(const Resolution& resolution, const path& dir) {
    // Only ever replace a directory `cx vendor` wrote itself.
    std::error_code ec;
    if (fs::is_directory(dir) && !std::filesystem::is_empty(dir, ec)) {
        auto config = fs::read_file(dir / "config.toml");
        if (!config || !config->starts_with(kMarker)) {
            return fail("`{}` exists and was not written by `cx vendor`; remove it or choose another `--dir`",
                        dir.string());
        }
    }
    if (auto removed = fs::remove_all(dir); !removed) {
        return forward_error(removed);
    }
    std::map<std::string, std::string> registries; // name -> URL
    std::map<std::string, registry::Index> indexes;  // by URL
    std::size_t count = 0;
    for (const auto& pkg : resolution.packages) {
        const auto kind = pkg.declaration.kind;
        // Conan and xrepo keep their packages in their own caches.
        if (pkg.kind == ResolvedPackage::Kind::Conan || pkg.kind == ResolvedPackage::Kind::Xmake) {
            term::note(std::format("`{}` comes from {}, which cx can't vendor; it is installed from there as usual",
                                   pkg.name, pkg.kind == ResolvedPackage::Kind::Conan ? "Conan" : "xrepo"));
            continue;
        }
        if (pkg.is_external() ||
            (kind != Dependency::Kind::Registry && kind != Dependency::Kind::Git)) {
            continue; // path dependencies are already local
        }
        const auto* locked = resolution.lockfile.find(pkg.name);
        Result<void> done;
        if (kind == Dependency::Kind::Registry) {
            const auto& name = pkg.declaration.registry.registry;
            auto url = registry::registry_url(name);
            if (!url) {
                return forward_error(url);
            }
            registries.emplace(config::registry_name(name), *url);
            auto it = indexes.find(*url);
            if (it == indexes.end()) {
                auto opened = discover::open_index(*url, name);
                if (!opened) {
                    return forward_error(opened);
                }
                it = indexes.emplace(*url, std::move(*opened)).first;
            }
            auto found =
                it->second.find(pkg.name, pkg.version->to_string(), locked != nullptr ? locked->revision : 1, true);
            if (!found) {
                return forward_error(found);
            }
            const auto* entry = *found;
            if (entry == nullptr) {
                return fail("`{}` {} is not in the registry at `{}` any more", pkg.name, *pkg.version, *url);
            }
            done = copy_package(pkg, locked, registry_dir(dir, pkg.name, pkg.version->to_string())).and_then([&] {
                return fs::write_file(dir / "index" / registry::index_path(pkg.name),
                                      registry::serialize_index_version(*entry));
            });
        } else {
            done = copy_package(pkg, locked, git_dir(dir, pkg.name, pkg.commit.value_or("")));
        }
        if (!done) {
            return forward_error(done);
        }
        term::status("Vendoring", "{} v{}", pkg.name, pkg.version ? pkg.version->to_string() : "?");
        ++count;
    }
    std::string config = std::string{kMarker} + " Don't edit it: run `cx vendor` again instead.\n";
    config += "dl = \"\" # not used: the sources are unpacked next to this file\n";
    if (!registries.empty()) {
        config += "\n# The registries the vendored packages come from, for the lockfile's sources.\n[registries]\n";
        for (const auto& [name, url] : registries) {
            config += std::format("{} = {}\n", toml::format_key(name), toml::quote(url));
        }
    }
    return fs::write_file(dir / "config.toml", config).transform([&] { return count; });
}

Result<void> verify(const path& package_dir) {
    const auto file = package_dir / kChecksumFile;
    if (!fs::is_regular_file(file)) {
        return fail("`{}` is missing from the vendored sources (or has no {}); run `cx vendor` again",
                    package_dir.string(), kChecksumFile);
    }
    return toml::parse_file(file).and_then([&](const toml::Table& doc) -> Result<void> {
        const auto* listed = toml::find(doc, "files");
        if (listed == nullptr || !listed->is_table()) {
            return fail("`{}` has no [files] table", file.string());
        }
        for (const auto& [name, sum] : listed->as_table()) {
            auto content = fs::read_file(package_dir / name);
            if (!content) {
                return fail("vendored file `{}` is missing; run `cx vendor` again", (package_dir / name).string());
            }
            if (!sum.is_string() || sha256_hex(*content) != sum.as_string()) {
                return fail("vendored file `{}` was modified (its SHA-256 doesn't match {}); to patch a "
                            "dependency, use a `path` dependency in cx.toml instead, or run `cx vendor` again",
                            (package_dir / name).string(), kChecksumFile);
            }
        }
        return files_of(package_dir).and_then([&](const std::vector<std::string>& files) -> Result<void> {
            for (const auto& f : files) {
                if (!listed->as_table().contains(f)) {
                    return fail("vendored file `{}` is not part of the vendored package; remove it, or run `cx "
                                "vendor` again",
                                (package_dir / f).string());
                }
            }
            return {};
        });
    });
}

Result<std::map<std::string, std::string>> registry_urls(const path& vendor) {
    const auto file = vendor / "config.toml";
    if (!fs::is_regular_file(file)) {
        return fail("`{}` is not a vendor directory (it has no config.toml); create it with `cx vendor`",
                    vendor.string());
    }
    return toml::parse_file(file).transform([](const toml::Table& doc) {
        std::map<std::string, std::string> out;
        if (const auto* registries = toml::find(doc, "registries"); registries != nullptr && registries->is_table()) {
            for (const auto& [name, url] : registries->as_table()) {
                if (url.is_string()) {
                    out.emplace(name, url.as_string());
                }
            }
        }
        return out;
    });
}

} // namespace cx::vendor
