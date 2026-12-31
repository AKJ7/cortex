/**
 * @file publish.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Package archives, index entries, and publishing to static and API registries.
 */
#include "cx/registry/publish.hpp"

#include "cx/buildsys/lints.hpp"
#include "cx/commands/self_update.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/layout.hpp"
#include "cx/project/manifest_edit.hpp"
#include "cx/registry/owners.hpp"
#include "cx/registry/search.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <ranges>

namespace cx::registry {
namespace {

using std::filesystem::path;

bool starts_with_ci(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() &&
           std::ranges::equal(text.substr(0, prefix.size()), prefix, [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
           });
}

/// Every regular file below `root`, relative and with `/`, skipping directories cx
/// owns or that never belong in a package.
Result<std::vector<std::string>> walk(const path& root) {
    std::vector<std::string> out;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it{root, ec};
    for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        const auto relative = it->path().lexically_relative(root).generic_string();
        if (it.depth() == 0 && it->is_directory(ec) &&
            (relative == "target" || relative == ".git" || relative == ".cx")) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec) && !ec) {
            out.push_back(relative);
        }
    }
    if (ec) {
        return fail("could not list the files of `{}`: {}", root.string(), ec.message());
    }
    std::ranges::sort(out);
    return out;
}

void put_le32(std::string& out, std::size_t value) {
    for (int i = 0; i < 4; ++i) {
        out += static_cast<char>((value >> (8 * i)) & 0xFFU);
    }
}

/// The token for writing to the registry, or an error that says how to get one.
Result<std::string> require_token(const Index& index, const http::Request& request) {
    if (!request.token) {
        return fail("publishing to `{}` needs a token: run `cx login` (with `--registry <NAME>` for a named "
                    "registry), set CX_TOKEN, or configure a `credential-provider` for it",
                    index.url());
    }
    return *request.token;
}

/// The body of an error response, shortened and without the token.
std::string response_detail(const http::Response& response, const std::optional<std::string>& token) {
    auto body = response.body.substr(0, 500);
    while (!body.empty() && (body.back() == '\n' || body.back() == '\r')) {
        body.pop_back();
    }
    if (token) {
        body = http::redact(std::move(body), *token);
    }
    return body.empty() ? std::string{} : ": " + body;
}

Result<void> send(const Index& index, http::Request request, std::string_view what) {
    return require_token(index, request).and_then([&](const std::string&) {
        request.method = "PUT";
        return http::get(request).and_then([&](const http::Response& response) -> Result<void> {
            if (response.ok()) {
                return {};
            }
            if (response.status == 401) {
                return std::unexpected(index.status_error(response.status, request.url));
            }
            // 403: the token is valid but may not do this; the server says why (scope, package, owner).
            if (response.status == 403) {
                return fail("registry `{}` refused `{}` (HTTP 403){}", index.url(), request.url,
                            response_detail(response, request.token));
            }
            return fail("{} failed: `{}` answered HTTP {}{}", what, request.url, response.status,
                        response_detail(response, request.token));
        });
    });
}

} // namespace

Result<std::vector<std::string>> package_files(const Manifest& m) {
    return walk(m.root).transform([&](const std::vector<std::string>& all) {
        // Directories that explicit targets live in (a main.* brings its directory along).
        std::vector<std::string> target_paths;
        for (const auto* specs : {&m.bins, &m.examples, &m.benches, &m.fuzz_targets}) {
            for (const auto& spec : *specs) {
                if (!spec.path) {
                    continue;
                }
                const auto p = path{*spec.path}.lexically_normal();
                target_paths.push_back(p.stem() == "main" && p.has_parent_path() ? p.parent_path().generic_string()
                                                                                  : p.generic_string());
            }
        }
        // Build scripts, and what generators read and run.
        target_paths.emplace_back("build.cmake");
        for (std::string_view script : {"build.c", "build.cc", "build.cpp", "build.cxx"}) {
            target_paths.emplace_back(script);
        }
        // The usage notes `cx info --usage` shows.
        if (m.usage) {
            target_paths.push_back(*m.usage);
        }
        for (const auto& g : m.generators) {
            target_paths.insert(target_paths.end(), g.inputs.begin(), g.inputs.end());
            if (g.command.front().find('/') != std::string::npos && !path{g.command.front()}.is_absolute()) {
                target_paths.push_back(path{g.command.front()}.lexically_normal().generic_string());
            }
        }
        // `[lib] modules` are part of the package whether or not their feature is on.
        if (m.lib_modules) {
            target_paths.insert(target_paths.end(), m.lib_modules->files.begin(), m.lib_modules->files.end());
        }
        constexpr std::array kDirs{"include", "src", "tests", "examples", "benches", "fuzz"};
        std::vector<std::string> out;
        for (const auto& file : all) {
            const auto first = file.substr(0, file.find('/'));
            const bool top_level = file.find('/') == std::string::npos;
            bool included = file == kManifestName || std::ranges::contains(kDirs, first) ||
                            (top_level && (starts_with_ci(file, "license") || starts_with_ci(file, "readme") ||
                                           starts_with_ci(file, "copying")));
            included = included || std::ranges::any_of(target_paths, [&](const std::string& p) {
                           return fs::glob_match(p, file);
                       });
            included =
                included || std::ranges::any_of(m.include, [&](const auto& p) { return fs::glob_match(p, file); });
            // `[[resource]]` files are part of the package even when `exclude` matches them: its
            // programs read them at run time.
            const bool resource = std::ranges::any_of(m.resources, [&](const ResourceSpec& r) {
                return std::ranges::any_of(r.files, [&](const std::string& glob) {
                    return !file.starts_with("target/") && fs::glob_match(glob, file);
                });
            });
            if ((included && file != kManifestName && file != kLockfileName &&
                 std::ranges::none_of(m.exclude, [&](const auto& p) { return fs::glob_match(p, file); })) ||
                (resource && file != kLockfileName)) {
                out.push_back(file);
            } else if (file == kManifestName) {
                out.push_back(file); // cx.toml is always included
            }
        }
        return out;
    });
}

Result<std::string> inline_dependency(const Dependency& dep) {
    std::vector<std::string> fields;
    const auto list = [](const std::vector<std::string>& items) {
        std::string out = "[";
        for (std::size_t i = 0; i < items.size(); ++i) {
            out += (i == 0 ? "" : ", ") + toml::quote(items[i]);
        }
        return out + "]";
    };
    switch (dep.kind) {
    case Dependency::Kind::Registry:
        fields.push_back("version = " + toml::quote(dep.registry.requirement));
        if (dep.registry.registry) {
            fields.push_back("registry = " + toml::quote(*dep.registry.registry));
        }
        break;
    case Dependency::Kind::Git:
        fields.push_back("git = " + toml::quote(dep.git.url));
        for (const auto& [key, value] :
             {std::pair{"tag", dep.git.tag}, std::pair{"branch", dep.git.branch}, std::pair{"rev", dep.git.rev}}) {
            if (value) {
                fields.push_back(std::format("{} = {}", key, toml::quote(*value)));
            }
        }
        break;
    case Dependency::Kind::System:
        if (dep.system.pkg_config) {
            fields.push_back("system = true");
            fields.push_back("pkg-config = " + toml::quote(*dep.system.pkg_config));
        } else {
            fields.push_back("system = " + toml::quote(dep.system.package));
        }
        if (dep.system.version) {
            fields.push_back("version = " + toml::quote(*dep.system.version));
        }
        if (!dep.system.components.empty()) {
            fields.push_back("components = " + list(dep.system.components));
        }
        break;
    case Dependency::Kind::Vcpkg:
        fields.push_back("vcpkg = " + toml::quote(dep.vcpkg.port));
        if (dep.system.package != dep.name) {
            fields.push_back("package = " + toml::quote(dep.system.package));
        }
        if (dep.system.version) {
            fields.push_back("version = " + toml::quote(*dep.system.version));
        }
        if (!dep.system.components.empty()) {
            fields.push_back("components = " + list(dep.system.components));
        }
        break;
    case Dependency::Kind::Conan:
        fields.push_back("conan = " + toml::quote(dep.conan.reference.to_string()));
        if (dep.conan.remote) {
            fields.push_back("remote = " + toml::quote(*dep.conan.remote));
        }
        if (dep.system.package != dep.name) {
            fields.push_back("package = " + toml::quote(dep.system.package));
        }
        if (!dep.system.components.empty()) {
            fields.push_back("components = " + list(dep.system.components));
        }
        break;
    case Dependency::Kind::Xmake: fields.push_back("xmake = " + toml::quote(dep.xmake.to_string())); break;
    case Dependency::Kind::Path:
        return fail("dependency `{}` comes from the workspace as a path dependency, which a package archive can't "
                    "contain",
                    dep.name);
    }
    if (!dep.features.empty()) {
        fields.push_back("features = " + list(dep.features));
    }
    if (dep.optional) {
        fields.emplace_back("optional = true");
    }
    if (!dep.default_features) {
        fields.emplace_back("default-features = false");
    }
    if (!dep.targets.empty()) {
        fields.push_back("targets = " + list(dep.targets));
    }
    if (!dep.options.empty()) {
        fields.push_back("options = " + list(dep.options));
    }
    if (dep.build_system != BuildSystem::Auto) {
        fields.push_back("build-system = " + toml::quote(to_string(dep.build_system)));
    }
    if (!dep.libs.empty()) {
        fields.push_back("libs = " + list(dep.libs));
    }
    if (!dep.include_dirs.empty()) {
        fields.push_back("include-dirs = " + list(dep.include_dirs));
    }
    if (dep.is_public) {
        fields.push_back(std::format("public = {}", *dep.is_public ? "true" : "false"));
    }
    if (dep.license) {
        fields.push_back("license = " + toml::quote(*dep.license));
    }
    if (dep.links) {
        fields.push_back("links = " + toml::quote(*dep.links));
    }
    std::string out = "{ ";
    for (std::size_t i = 0; i < fields.size(); ++i) {
        out += (i == 0 ? "" : ", ") + fields[i];
    }
    return out + " }";
}

namespace {

/// cx.toml as it goes into the archive: `workspace = true` replaced by the declaration.
/// The manifest text without the tables named `name` (`[patch]`: they only count in the root,
/// and their diff files needn't be in the package).
std::string without_tables(std::string_view text, std::string_view name) {
    std::string out;
    bool skipping = false;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end == std::string_view::npos ? text.size() : end + 1);
        text.remove_prefix(line.size());
        const auto start = line.find_first_not_of(" \t");
        if (start != std::string_view::npos && line[start] == '[') {
            auto inner = line.substr(start + 1);
            inner = inner.substr(0, inner.find(']'));
            const auto first = inner.find_first_not_of(" \t");
            inner = first == std::string_view::npos ? std::string_view{} : inner.substr(first);
            const auto key_end = inner.find_first_of(" \t.");
            skipping = !line.substr(start).starts_with("[[") && inner.substr(0, key_end) == name;
        }
        if (!skipping) {
            out += line;
        }
    }
    return out;
}

Result<std::string> packaged_manifest(const Manifest& m, std::string text) {
    if (!m.patches.empty()) {
        text = without_tables(text, "patch");
    }
    // `[lints] workspace = true` means nothing outside the workspace: write the lints out.
    if (m.lints) {
        if (auto doc = toml::parse(text); doc) {
            const auto* table = toml::find(*doc, "lints");
            if (table != nullptr && table->is_table() && toml::find(table->as_table(), "workspace") != nullptr) {
                text = without_tables(text, "lints");
                if (!text.empty() && !text.ends_with('\n')) {
                    text += '\n';
                }
                text += "\n" + lints::to_toml(*m.lints);
            }
        }
    }
    for (const auto& [section, deps] : {std::pair{0, &m.dependencies}, std::pair{1, &m.dev_dependencies},
                                        std::pair{2, &m.build_dependencies}}) {
        for (const auto& dep : *deps) {
            if (!dep.inherited) {
                continue;
            }
            auto value = inline_dependency(dep);
            if (!value) {
                return forward_error(value);
            }
            const auto where = section == 2 ? std::string{"build-dependencies"} : dependency_section(dep, section == 1);
            auto updated = upsert_dependency(text, where, dep.name, *value);
            if (!updated) {
                return forward_error(updated);
            }
            text = std::move(*updated);
        }
    }
    return text;
}

} // namespace

Result<PackageArchive> build_archive(const Manifest& m, const path& target_dir) {
    if (!m.patches.empty()) {
        // Like Cargo's [patch]: only the root's count, so the package's users don't get them.
        std::string names;
        for (const auto& [name, _] : m.patches) {
            names += (names.empty() ? "`" : ", `") + name + "`";
        }
        term::warn(std::format("`{}` patches {} with `[patch]`, which only applies when it is the root: its users "
                               "build the unpatched dependencies",
                               m.name, names));
    }
    if (!m.resolver.constraints.empty() || !m.resolver.overrides.empty()) {
        term::note(std::format("`{}` has `[resolver.constraints]` or `[resolver.overrides]`, which only apply when it "
                               "is the root: its users resolve without them",
                               m.name));
    }
    return package_files(m).and_then([&](const std::vector<std::string>& files) -> Result<PackageArchive> {
        for (const auto& r : m.resources) {
            for (const auto& glob : r.files) {
                if (std::ranges::none_of(files, [&](const std::string& f) { return fs::glob_match(glob, f); })) {
                    term::warn(std::format("`[[resource]]` files `{}` matches no file, so the package has none of "
                                           "it; programs that read it will miss it",
                                           glob));
                }
            }
        }
        const auto prefix = std::format("{}-{}", package_file_name(m.name), m.version);
        std::vector<archive::File> entries;
        for (const auto& file : files) {
            auto content = fs::read_file(m.root / file).and_then([&](std::string text) {
                return file == kManifestName ? packaged_manifest(m, std::move(text)) : Result<std::string>{text};
            });
            if (!content) {
                return forward_error(content);
            }
            std::error_code ec;
            const auto perms = std::filesystem::status(m.root / file, ec).permissions();
            const bool executable = !ec && (perms & std::filesystem::perms::owner_exec) != std::filesystem::perms::none;
            entries.push_back({.path = prefix + "/" + file, .content = std::move(*content), .executable = executable});
        }
        return archive::tar(std::move(entries)).and_then([&](const std::string& tarball) {
            PackageArchive out;
            out.path = target_dir / "package" / (prefix + ".tar.gz");
            out.bytes = archive::gzip(tarball);
            out.checksum = "sha256:" + sha256_hex(out.bytes);
            out.files = files.size();
            return fs::write_file(out.path, out.bytes).transform([&] { return std::move(out); });
        });
    });
}

Result<void> check_publishable(const Manifest& m) {
    if (m.cmake_build) {
        return fail("`{}` sets `build = \"cmake\"`, so it isn't a cx package that others can build from its "
                    "cx.toml; add it to an index as a plain CMake package instead (an entry with `url`, "
                    "as in the book's \"Upstream archives and overlays\")",
                    m.name);
    }
    std::vector<std::string> missing;
    if (!m.description || m.description->empty()) {
        missing.emplace_back("description = \"...\"");
    }
    if (!m.license || m.license->empty()) {
        missing.emplace_back("license = \"...\"");
    }
    if (missing.empty()) {
        return {};
    }
    std::string lines;
    for (const auto& line : missing) {
        lines += "\n    " + line;
    }
    return fail("a registry package needs a description and a license; add to [package] in `{}`:{}",
                m.manifest_path().string(), lines);
}

Result<IndexVersion> make_index_entry(
    const Manifest& m, const std::string& checksum, const std::string& index_url,
    const std::function<Result<std::string>(const std::optional<std::string>&)>& registry_url_of) {
    auto version = Version::parse(m.version);
    if (!version) {
        return forward_error(version);
    }
    IndexVersion entry;
    entry.version = std::move(*version);
    entry.upstream_version = m.version;
    entry.checksum = checksum;
    entry.cx_package = true;
    entry.build_script = m.has_build_scripts();
    entry.language = std::string{to_string(m.language)};
    entry.standard = m.standard;
    entry.interface_standard = m.interface_standard;
    entry.freestanding = m.freestanding;
    entry.features = m.features;
    // GPU languages from the sources (the server sees the same files in the archive). A layout
    // that doesn't scan fails the package's verification build anyway.
    if (auto layout = scan_layout(m)) {
        entry.languages = gpu_languages(*layout);
    }
    entry.description = m.description;
    entry.license = m.license;
    entry.links = m.links;
    // Without `package.cx-version`, the newest key the manifest uses says.
    entry.cx_version = cx_version_text(m.cx_version.value_or(needed_cx_version(m).first));
    std::vector<std::pair<const Dependency*, bool>> declared; // (dependency, is a build-dependency)
    for (const auto& dep : m.dependencies) {
        declared.emplace_back(&dep, false);
    }
    for (const auto& dep : m.build_dependencies) {
        declared.emplace_back(&dep, true);
    }
    for (const auto& [dep_ptr, is_build] : declared) {
        const auto& dep = *dep_ptr;
        switch (dep.kind) {
        case Dependency::Kind::System:
        case Dependency::Kind::Vcpkg:
        case Dependency::Kind::Conan:
        case Dependency::Kind::Xmake: continue; // read from the package's cx.toml, not the index
        case Dependency::Kind::Git:
        case Dependency::Kind::Path:
            return fail("dependency `{0}` is a {1} dependency; a registry package can only depend on registry "
                        "packages. Publish `{0}` first, then use `{0} = \"^<version>\"`",
                        dep.name, dep.kind == Dependency::Kind::Git ? "git" : "path");
        case Dependency::Kind::Registry: break;
        }
        auto url = registry_url_of(dep.registry.registry);
        if (!url) {
            return forward_error(url);
        }
        if (*url != index_url) {
            return fail("dependency `{}` comes from the registry at `{}`, but the package is published to `{}`; "
                        "dependencies must come from the same registry",
                        dep.name, *url, index_url);
        }
        entry.dependencies.push_back({.name = dep.name,
                                      .requirement = dep.registry.requirement,
                                      .optional = dep.optional,
                                      .features = dep.features,
                                      .default_features = dep.default_features,
                                      .platform = dep.platform,
                                      .build = is_build});
    }
    return entry;
}

Result<std::vector<std::size_t>> publish_order(std::span<const Manifest> packages) {
    std::vector<std::size_t> order;
    std::vector<std::size_t> stack;
    const std::function<Result<void>(std::size_t)> visit = [&](std::size_t i) -> Result<void> {
        if (std::ranges::contains(order, i)) {
            return {};
        }
        if (const auto start = std::ranges::find(stack, i); start != stack.end()) {
            std::string cycle;
            for (auto it = start; it != stack.end(); ++it) {
                cycle += packages[*it].name + " -> ";
            }
            return fail("the members depend on each other in a cycle, so none of them can be published first: {}{}",
                        cycle, packages[i].name);
        }
        stack.push_back(i);
        for (std::size_t j = 0; j < packages.size(); ++j) {
            const auto needs = [&](const std::vector<Dependency>& deps) {
                return std::ranges::contains(deps, packages[j].name, &Dependency::name);
            };
            if (needs(packages[i].dependencies) || needs(packages[i].build_dependencies)) {
                if (auto r = visit(j); !r) {
                    return r;
                }
            }
        }
        stack.pop_back();
        order.push_back(i);
        return {};
    };
    for (std::size_t i = 0; i < packages.size(); ++i) {
        if (auto r = visit(i); !r) {
            return forward_error(r);
        }
    }
    return order;
}

bool has_version(const std::vector<IndexVersion>& versions, std::string_view version) {
    return std::ranges::any_of(versions, [&](const IndexVersion& v) { return v.version.to_string() == version; });
}

Result<void>
check_member_dependencies(const Manifest& package, std::span<const Manifest> members,
                          const std::vector<std::string>& publishing,
                          const std::function<Result<std::vector<Version>>(const std::string&)>& published) {
    for (const auto* list : {&package.dependencies, &package.build_dependencies}) {
        for (const auto& dep : *list) {
            const auto member = std::ranges::find(members, dep.name, &Manifest::name);
            if (member == members.end()) {
                continue;
            }
            if (dep.kind == Dependency::Kind::Path) {
                return fail("`{0}` depends on the member `{1}` by path, which means nothing outside the workspace; "
                            "write `{2} = \"^{3}\"` {4} instead (inside the workspace, `{1}` is still the member)",
                            package.name, dep.name, toml::format_key(dep.name), member->version,
                            dep.inherited ? "in `[workspace.dependencies]`" : "in its cx.toml");
            }
            if (dep.kind != Dependency::Kind::Registry) {
                continue;
            }
            const auto version = Version::parse(member->version);
            if (version && std::ranges::contains(publishing, dep.name) && dep.registry.versions.contains(*version)) {
                continue;
            }
            auto versions = published(dep.name);
            if (!versions) {
                return forward_error(versions);
            }
            if (std::ranges::any_of(*versions, [&](const Version& v) { return dep.registry.versions.contains(v); })) {
                continue;
            }
            return fail("`{}` depends on the member `{}` {}, which the registry doesn't have{}", package.name, dep.name,
                        dep.registry.requirement,
                        member->publish ? std::format("; publish it too (`-p {}`, or `--workspace`)", dep.name)
                                        : std::string{", and the member has `publish = false`"});
        }
    }
    return {};
}

Result<std::string> archive_key(const Index& index, const std::string& name, const IndexVersion& version) {
    const auto url = index.archive_url(name, version);
    if (http::is_http_url(url)) {
        return fail("the registry's `dl` template points at `{}`, outside the index's directory", url);
    }
    return file_url_path(url).transform([](const path& file) { return file.generic_string(); }).value_or(url);
}

Result<void> publish_static(const Index& index, const std::string& name, const PackageArchive& archive,
                            const IndexVersion& entry) {
    LocalStorage storage{index.local_root()};
    return publish_static(index, storage, name, archive, entry);
}

Result<void> publish_static(const Index& index, Storage& storage, const std::string& name,
                            const PackageArchive& archive, const IndexVersion& entry) {
    const auto url = index.archive_url(name, entry.version);
    if (http::is_http_url(url)) {
        return fail("the registry's `dl` template points at `{}`; cx can only copy archives into a local "
                    "directory. Upload `{}` there yourself, or use an `api` registry",
                    url, archive.path.string());
    }
    const auto destination =
        file_url_path(url).transform([](const path& p) { return p.generic_string(); }).value_or(url);
    auto there = storage.size(destination);
    if (!there) {
        return forward_error(there);
    }
    if (*there) {
        return fail("`{}` already exists; a published version can't be replaced (publish a new version)",
                    (index.local_root() / destination).string());
    }
    for (const auto& binary : archive.binaries) {
        if (auto written = storage.write(binary.path, binary.bytes); !written) {
            return forward_error(written);
        }
    }
    const auto index_file = index_path(name);
    // The archive first: the index must never name an archive that isn't there.
    return storage.write(destination, archive.bytes)
        .and_then([&] { return storage.read(index_file); })
        .and_then([&](const std::optional<std::string>& existing) {
            // Append, never rewrite: index files only grow (design doc §4.3).
            auto text = existing.value_or("");
            if (!text.empty()) {
                text += text.ends_with("\n\n") ? "" : (text.ends_with('\n') ? "\n" : "\n\n");
            }
            text += serialize_index_version(entry);
            return storage.write(index_file, text);
        })
        .and_then([&] { return update_search_file(storage, name); });
}

std::string upload_body(std::string_view entry_text, const PackageArchive& archive) {
    std::string body;
    put_le32(body, entry_text.size());
    body += entry_text;
    put_le32(body, archive.bytes.size());
    body += archive.bytes;
    // Then each binary: its path and its bytes.
    for (const auto& binary : archive.binaries) {
        put_le32(body, binary.path.size());
        body += binary.path;
        put_le32(body, binary.bytes.size());
        body += binary.bytes;
    }
    return body;
}

Result<void> publish_api(const Index& index, const std::string& name, const PackageArchive& archive,
                         const IndexVersion& entry, const std::optional<std::string>& token) {
    const auto entry_text = serialize_index_version(entry);
    const auto url = std::format("{}/v1/packages/{}/{}", *index.api(), name, entry.version);
    // A token from trusted publishing replaces the registry's credential providers.
    auto prepared = token ? Result<http::Request>{http::Request{.url = url, .token = *token}} : index.api_request(url);
    return std::move(prepared).and_then([&](http::Request request) {
        request.content_type = "application/x-cx-package";
        request.body = upload_body(entry_text, archive);
        return send(index, std::move(request), "publishing");
    });
}

Result<void> check_binary_url(const IndexBinary& binary, std::string_view name, std::string_view version) {
    const auto prefix = std::format("binaries/{}/{}/", package_file_name(name), version);
    const std::string_view file = std::string_view{binary.url}.substr(std::min(prefix.size(), binary.url.size()));
    if (!binary.url.starts_with(prefix) || file.empty() || file.find_first_of("/\\") != std::string_view::npos ||
        file.starts_with('.')) {
        return fail("the binary for `{}` must be stored by the registry, at `{}<file>`, not `{}`", binary.platform,
                    prefix, binary.url);
    }
    return {};
}

Result<std::pair<std::vector<IndexBinary>, std::vector<BinaryArchive>>>
dist_binaries(const std::filesystem::path& dir, std::string_view name, std::string_view version,
              const std::vector<std::string>& bins, std::string_view manifest_name) {
    using Out = std::pair<std::vector<IndexBinary>, std::vector<BinaryArchive>>;
    const auto manifest = dir / manifest_name;
    return fs::read_file(manifest)
        .and_then([&](const std::string& text) { return self_update::parse_release(text, manifest.string()); })
        .and_then([&](const self_update::Release& release) -> Result<Out> {
            if (release.version.to_string() != version) {
                return fail("`{}` is for version {}, but the package is {}; run `cx dist` again", manifest.string(),
                            release.version, version);
            }
            Out out;
            for (const auto& asset : release.assets) {
                auto bytes = fs::read_file(dir / asset.file);
                if (!bytes) {
                    return forward_error(bytes);
                }
                if (sha256_hex(*bytes) != asset.sha256) {
                    return fail("`{}` doesn't match its SHA-256 in `{}`; run `cx dist` again",
                                (dir / asset.file).string(), manifest.string());
                }
                const auto path = std::format("binaries/{}/{}/{}", package_file_name(name), version, asset.file);
                out.first.push_back(
                    {.platform = asset.platform, .url = path, .checksum = "sha256:" + asset.sha256, .bins = bins});
                out.second.push_back({.path = path, .bytes = std::move(*bytes)});
            }
            return out;
        });
}

Result<std::string> set_yanked(std::string_view text, const Version& version, bool yanked) {
    std::vector<std::string> lines;
    for (auto part : text | std::views::split('\n')) {
        lines.emplace_back(part.begin(), part.end());
    }
    const auto trim = [](std::string_view s) {
        const auto first = s.find_first_not_of(" \t\r");
        if (first == std::string_view::npos) {
            return std::string_view{};
        }
        return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
    };
    const auto key_of = [&](std::string_view line) -> std::string_view {
        line = trim(line);
        const auto eq = line.find('=');
        return eq == std::string_view::npos ? std::string_view{} : trim(line.substr(0, eq));
    };
    bool found = false;
    const auto wanted = toml::quote(version.to_string());
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (trim(lines[i]) != "[[version]]") {
            continue;
        }
        // The block's own keys end at the next table header.
        std::size_t end = i + 1;
        while (end < lines.size() && !trim(lines[end]).starts_with('[')) {
            ++end;
        }
        std::optional<std::size_t> version_line;
        std::optional<std::size_t> yanked_line;
        for (std::size_t k = i + 1; k < end; ++k) {
            const auto key = key_of(lines[k]);
            if (key == "version" && trim(lines[k].substr(lines[k].find('=') + 1)) == wanted) {
                version_line = k;
            } else if (key == "yanked") {
                yanked_line = k;
            }
        }
        if (!version_line) {
            continue;
        }
        const auto line = std::format("yanked = {}", yanked ? "true" : "false");
        if (yanked_line) {
            lines[*yanked_line] = line;
        } else if (yanked) {
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(*version_line) + 1, line);
        }
        found = true;
    }
    if (found) {
        std::string out;
        for (std::size_t k = 0; k < lines.size(); ++k) {
            out += lines[k];
            if (k + 1 < lines.size()) {
                out += '\n';
            }
        }
        return out;
    }
    return fail("version {} is not in the index", version);
}

Result<void> yank(const Index& index, const std::string& name, const Version& version, bool yanked) {
    if (!index.local_root().empty()) {
        const auto file = index.local_root() / index_path(name);
        if (!fs::exists(file)) {
            return fail("`{}` is not in the registry at `{}`", name, index.url());
        }
        return fs::read_file(file)
            .and_then([&](const std::string& text) { return set_yanked(text, version, yanked); })
            .transform_error(context(std::format("`{}`", name)))
            .and_then([&](const std::string& updated) { return fs::write_file(file, updated); })
            .and_then([&] { return update_search_file(index.local_root(), name); });
    }
    if (!index.api()) {
        return fail("the registry at `{}` has no `api` in its config.toml; yank in a local checkout of the index "
                    "with `--index <DIR>`",
                    index.url());
    }
    return index.api_request(std::format("{}/v1/packages/{}/{}/{}", *index.api(), name, version, yanked ? "yank" : "unyank"))
        .and_then([&](http::Request request) {
            return send(index, std::move(request), yanked ? "yanking" : "un-yanking");
        });
}

namespace {

/// `<api>/v1/packages/<name>/owners`, or an error for a registry without a server.
Result<std::string> owners_url(const Index& index, const std::string& name) {
    if (!index.api()) {
        return fail("the registry at `{}` is static (its config.toml has no `api`), so it has no package owners; "
                    "owners need a `cx-registry` server",
                    index.url());
    }
    return std::format("{}/v1/packages/{}/owners", *index.api(), name);
}

} // namespace

Result<std::vector<std::string>> list_owners(const Index& index, const std::string& name) {
    return owners_url(index, name)
        .and_then([&](std::string url) { return index.api_request(std::move(url)); })
        .and_then([&](const http::Request& request) {
            return http::get(request).and_then([&](const http::Response& response) -> Result<std::vector<std::string>> {
                if (response.status == 404) {
                    return fail("`{}` is not in the registry at `{}`", name, index.url());
                }
                if (!response.ok()) {
                    return fail("listing the owners of `{}` failed: `{}` answered HTTP {}{}", name, request.url,
                                response.status, response_detail(response, request.token));
                }
                return owners::parse_owner_list(response.body, true)
                    .transform_error(context(std::format("the answer of `{}`", request.url)));
            });
        });
}

Result<void> change_owners(const Index& index, const std::string& name, const std::vector<std::string>& names,
                           bool add) {
    return owners_url(index, name)
        .and_then([&](std::string url) { return index.api_request(std::move(url)); })
        .and_then([&](http::Request request) -> Result<void> {
            if (!request.token) {
                return fail("changing the owners of `{}` needs a token: run `cx login` (with `--registry <NAME>` for "
                            "a named registry), or set CX_TOKEN",
                            name);
            }
            request.method = add ? "PUT" : "DELETE";
            request.body = owners::format_owner_list(names);
            request.content_type = "application/toml";
            return http::get(request).and_then([&](const http::Response& response) -> Result<void> {
                if (response.ok()) {
                    return {};
                }
                return fail("{} the owners of `{}` failed: `{}` answered HTTP {}{}",
                            add ? "adding to" : "removing from", name, request.url, response.status,
                            response_detail(response, request.token));
            });
        });
}

} // namespace cx::registry
