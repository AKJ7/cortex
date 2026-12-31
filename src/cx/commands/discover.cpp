#include "cx/commands/discover.hpp"

#include "cx/config/config.hpp"
#include "cx/formats/signing.hpp"
#include "cx/formats/toml.hpp"
#include "cx/resolve/lockfile.hpp"
#include "cx/resolve/version_set.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <format>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace cx::discover {

namespace {

/// The configured registry name of an index URL (nullopt: the default one), for its
/// token and keys.
std::optional<std::string> registry_name_for(const std::string& url) {
    for (const auto& [key, entry] : config::current().entries) {
        if (key.starts_with("registries.") && entry.value.is_string() && entry.value.as_string() == url) {
            const auto name = key.substr(11);
            return name == "default" ? std::nullopt : std::optional{name};
        }
    }
    return std::nullopt;
}

std::string list(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        out += (i == 0 ? "" : ", ") + toml::quote(items[i]);
    }
    return out + "]";
}

std::string language_name(const registry::IndexVersion& v) {
    if (!v.language || !v.standard) {
        return {};
    }
    const auto name = *v.language == "c" ? "C" : "C++";
    if (v.interface_standard && v.interface_standard != v.standard) {
        return std::format("{}{} (its headers need {}{})", name, *v.standard, name, *v.interface_standard);
    }
    return std::format("{}{}", name, *v.standard);
}

int kind_order(std::string_view kind) {
    constexpr std::array<std::string_view, 4> kOrder{"normal", "build", "dev", "transitive"};
    return static_cast<int>(std::ranges::find(kOrder, kind) - kOrder.begin());
}

/// `name = "requirement"` for `[dependencies]`, naming the registry when it isn't the default one.
std::string dependency_line(const std::string& name, const std::string& requirement,
                            const std::optional<std::string>& registry) {
    const auto version = toml::quote(requirement);
    return std::format("{} = {}", toml::format_key(name),
                       registry ? std::format("{{ version = {}, registry = {} }}", version, toml::quote(*registry))
                                : version);
}

} // namespace

Result<registry::Index> open_index(const std::string& url, const std::optional<std::string>& name) {
    std::vector<signing::PublicKey> keys;
    for (const auto& text : config::current().keys(name)) {
        auto key = signing::parse_public_key(text);
        if (!key) {
            return std::unexpected(
                std::move(key).error().with_context(std::format("`registries.{}.keys`", config::registry_name(name))));
        }
        keys.push_back(*key);
    }
    return registry::Index::open(url, name, config::token_source(name), std::move(keys));
}

std::string format_search(const std::vector<registry::SearchEntry>& entries,
                          const std::optional<std::string>& registry) {
    std::vector<std::string> lefts;
    std::size_t width = 0;
    for (const auto& e : entries) {
        lefts.push_back(dependency_line(e.name, e.version, registry));
        width = std::max(width, lefts.back().size());
    }
    std::string out;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].description.empty()) {
            out += lefts[i] + "\n";
        } else {
            out += std::format("{:<{}}  # {}\n", lefts[i], width, entries[i].description);
        }
    }
    return out;
}

Result<const registry::IndexVersion*> pick_version(const std::string& name,
                                                   const std::vector<registry::IndexVersion>& versions,
                                                   const std::optional<std::string>& requirement) {
    if (versions.empty()) {
        return fail("`{}` is not in the registry", name);
    }
    if (requirement) {
        if (auto exact = Version::parse(*requirement)) {
            auto it = std::ranges::find(versions, *exact, &registry::IndexVersion::version);
            if (it == versions.end()) {
                return fail("`{}` has no version {}; `cx info {}` lists them", name, *exact, name);
            }
            return &*it;
        }
    }
    std::optional<VersionSet> allowed;
    if (requirement) {
        auto parsed = VersionSet::parse_requirement(*requirement);
        if (!parsed) {
            return forward_error(parsed);
        }
        allowed = std::move(*parsed);
    }
    const registry::IndexVersion* best = nullptr;
    for (const auto& v : versions) {
        if (v.yanked || (allowed && !allowed->contains(v.version))) {
            continue;
        }
        if (best == nullptr || (best->version.is_prerelease() && !v.version.is_prerelease()) ||
            (best->version.is_prerelease() == v.version.is_prerelease() && best->version < v.version)) {
            best = &v;
        }
    }
    if (best == nullptr) {
        return requirement ? fail("no version of `{}` matches `{}` (yanked ones don't count)", name, *requirement)
                           : fail("every version of `{}` is yanked", name);
    }
    return best;
}

std::string format_info(const std::string& name, const std::vector<registry::IndexVersion>& versions,
                        const registry::IndexVersion& shown, const std::string& source_url,
                        const std::string& registry_url, const std::optional<std::string>& registry) {
    using term::Style;
    constexpr auto kOut = term::Stream::Out;
    const auto label = [](std::string_view text) { return term::paint_padded(text, 13, Style::Header, kOut); };
    std::string out = std::format("{} {}{}\n", term::paint(name, Style::Bold, kOut), shown.version,
                                  shown.yanked ? term::paint(" (yanked)", Style::Warning, kOut) : "");
    if (shown.description) {
        out += *shown.description + "\n";
    }
    out += "\n";
    if (shown.revision != 1) {
        out += std::format("{}{} (its registry entry was repaired; `cx.lock` keeps the one it has)\n",
                           label("revision:"), shown.revision);
    }
    if (shown.license) {
        out += std::format("{}{}\n", label("license:"), *shown.license);
    }
    if (shown.links) {
        out += std::format("{}{}\n", label("links:"), *shown.links);
    }
    if (const auto language = language_name(shown); !language.empty()) {
        out += std::format("{}{}\n", label("standard:"), language);
    }
    out += std::format("{}{}{}\n", label("build:"), shown.cx_package ? "cx package" : "plain CMake project",
                       shown.build_script ? " that runs its own code while building (build-script)" : "");
    if (shown.freestanding.value_or(false)) {
        out += std::format("{}works without a hosted C or C++ library\n", label("bare metal:"));
    }
    if (!shown.targets.empty()) {
        out += std::format("{}{}\n", label("targets:"), list(shown.targets));
    }
    if (!shown.languages.empty()) {
        // A toolkit (CUDA, ROCm) is needed to build it, unless its GPU code sits behind a feature.
        out += std::format("{}{}\n", label("gpu:"), list(shown.languages));
    }
    out += std::format("{}{}\n", label("source:"), source_url);
    out += std::format("{}{}\n", label("registry:"), registry_url);
    out += std::format("{}{}\n", label("add with:"), dependency_line(name, "^" + shown.version.to_string(), registry));
    if (!shown.features.empty()) {
        out += "\n" + term::paint("features:", Style::Header, kOut) + "\n";
        for (const auto& [feature, enables] : shown.features) {
            out += std::format("  {} = {}\n", toml::format_key(feature), list(enables));
        }
    }
    if (!shown.dependencies.empty()) {
        out += "\n" + term::paint("dependencies:", Style::Header, kOut) + "\n";
        for (const auto& d : shown.dependencies) {
            std::vector<std::string> notes;
            if (d.optional) {
                notes.emplace_back("optional");
            }
            if (d.build) {
                notes.emplace_back("build");
            }
            if (d.platform) {
                notes.push_back("on " + *d.platform);
            }
            if (!d.features.empty()) {
                notes.push_back("features " + list(d.features));
            }
            if (!d.default_features) {
                notes.emplace_back("no default features");
            }
            std::string extra;
            for (const auto& n : notes) {
                extra += (extra.empty() ? "" : ", ") + n;
            }
            out += std::format("  {} = {}{}\n", toml::format_key(d.name), toml::quote(d.requirement),
                               extra.empty() ? "" : term::paint("  (" + extra + ")", Style::Dim, kOut));
        }
    }
    out += "\n" + term::paint("versions:", Style::Header, kOut) + "\n";
    // Newest first, the way people read release lists.
    for (auto it = versions.rbegin(); it != versions.rend(); ++it) {
        out += std::format("  {}{}\n", it->version, it->yanked ? term::paint(" (yanked)", Style::Warning, kOut) : "");
    }
    return out;
}

json::Value info_message(const std::string& name, const std::vector<registry::IndexVersion>& versions,
                         const registry::IndexVersion& shown, const std::string& source_url,
                         const std::string& registry_url) {
    const auto optional = [](const std::optional<std::string>& v) { return v ? json::Value{*v} : json::Value{}; };
    auto out = json::Value{json::Object{}};
    out.set("reason", "package-info");
    out.set("format_version", 1);
    out.set("name", name);
    out.set("version", shown.version.to_string());
    out.set("revision", static_cast<std::int64_t>(shown.revision));
    out.set("yanked", shown.yanked);
    out.set("description", optional(shown.description));
    out.set("license", optional(shown.license));
    out.set("links", optional(shown.links));
    out.set("language", optional(shown.language));
    out.set("standard", shown.standard ? json::Value{*shown.standard} : json::Value{});
    out.set("interface_standard", shown.public_standard() ? json::Value{*shown.public_standard()} : json::Value{});
    out.set("build", shown.cx_package ? "cx" : "cmake");
    out.set("build_script", shown.build_script);
    out.set("freestanding", shown.freestanding ? json::Value{*shown.freestanding} : json::Value{});
    out.set("targets", json::strings(shown.targets));
    out.set("languages", json::strings(shown.languages));
    out.set("source", source_url);
    out.set("registry", registry_url);
    json::Value features{json::Object{}};
    for (const auto& [feature, enables] : shown.features) {
        features.set(feature, json::strings(enables));
    }
    out.set("features", std::move(features));
    json::Array deps;
    for (const auto& d : shown.dependencies) {
        json::Value dep{json::Object{}};
        dep.set("name", d.name);
        dep.set("requirement", d.requirement);
        dep.set("optional", d.optional);
        dep.set("features", json::strings(d.features));
        dep.set("default_features", d.default_features);
        dep.set("target", optional(d.platform));
        dep.set("build", d.build);
        deps.push_back(std::move(dep));
    }
    out.set("dependencies", std::move(deps));
    json::Array all;
    for (const auto& v : versions) {
        json::Value item{json::Object{}};
        item.set("version", v.version.to_string());
        item.set("revision", static_cast<std::int64_t>(v.revision));
        item.set("yanked", v.yanked);
        all.push_back(std::move(item));
    }
    out.set("versions", std::move(all));
    return out;
}

std::optional<std::string> usage_section(std::string_view markdown) {
    // The level of an ATX heading line (`## Usage`), 0 for any other line.
    const auto heading_level = [](std::string_view line) -> std::size_t {
        const auto hashes = line.find_first_not_of('#');
        if (hashes == 0 || hashes == std::string_view::npos || hashes > 6 || line[hashes] != ' ') {
            return 0;
        }
        return hashes;
    };
    const auto is_usage = [](std::string_view title) {
        while (!title.empty() && (title.back() == ' ' || title.back() == '#' || title.back() == '\r')) {
            title.remove_suffix(1);
        }
        return title.size() == 5 && std::ranges::equal(title, std::string_view{"usage"}, [](char a, char b) {
                   return std::tolower(static_cast<unsigned char>(a)) == b;
               });
    };
    std::string out;
    std::size_t level = 0; // of the Usage heading, once found
    bool fenced = false;
    std::size_t pos = 0;
    while (pos < markdown.size()) {
        const auto end = markdown.find('\n', pos);
        const auto line = markdown.substr(pos, end == std::string_view::npos ? std::string_view::npos : end - pos);
        pos = end == std::string_view::npos ? markdown.size() : end + 1;
        const auto lead = line.find_first_not_of(' ');
        const auto body = lead == std::string_view::npos ? std::string_view{} : line.substr(lead);
        if (body.starts_with("```") || body.starts_with("~~~")) {
            fenced = !fenced;
        }
        const auto this_level = fenced || body.starts_with("```") || body.starts_with("~~~") ? 0 : heading_level(line);
        if (level == 0) {
            if (this_level > 0 && is_usage(line.substr(this_level + 1))) {
                level = this_level;
                out += line;
                out += '\n';
            }
            continue;
        }
        if (this_level > 0 && this_level <= level) {
            break;
        }
        out += line;
        out += '\n';
    }
    if (level == 0) {
        return std::nullopt;
    }
    while (out.ends_with("\n\n")) {
        out.pop_back();
    }
    return out;
}

Result<std::optional<std::string>> usage_notes(const std::filesystem::path& dir,
                                               const std::optional<std::string>& usage) {
    if (usage) {
        const auto file = dir / *usage;
        if (!fs::is_regular_file(file)) {
            return fail("the package's `package.usage` names `{}`, which isn't in the package", *usage);
        }
        return fs::read_file(file).transform([](std::string text) { return std::optional{std::move(text)}; });
    }
    auto files = fs::list_files(dir, false);
    if (!files) {
        return forward_error(files);
    }
    std::ranges::sort(*files);
    for (const auto& file : *files) {
        auto name = file.filename().string();
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name != "readme.md" && name != "readme") {
            continue;
        }
        auto text = fs::read_file(file);
        if (!text) {
            return forward_error(text);
        }
        return usage_section(*text);
    }
    return std::optional<std::string>{};
}

std::optional<Version> newest(const std::vector<registry::IndexVersion>& versions, bool prerelease) {
    std::optional<Version> out;
    for (const auto& v : versions) {
        if (v.yanked || (v.version.is_prerelease() && !prerelease)) {
            continue;
        }
        if (!out || *out < v.version) {
            out = v.version;
        }
    }
    return out;
}

std::string format_outdated(const std::vector<OutdatedRow>& rows) {
    const bool members = std::ranges::any_of(rows, [](const OutdatedRow& r) { return !r.member.empty(); });
    const bool held = std::ranges::any_of(rows, [](const OutdatedRow& r) { return r.held_back.has_value(); });
    std::vector<std::vector<std::string>> table;
    std::vector<std::string> header;
    if (members) {
        header.emplace_back("Member");
    }
    for (const char* column : {"Name", "Locked", "Compatible", "Latest"}) {
        header.emplace_back(column);
    }
    if (held) {
        header.emplace_back("Held back");
    }
    header.emplace_back("Kind");
    table.push_back(std::move(header));
    for (const auto& r : rows) {
        std::vector<std::string> line;
        if (members) {
            line.push_back(r.member);
        }
        line.push_back(r.name);
        line.push_back(r.locked.value_or("-"));
        line.push_back(r.compatible.value_or("-"));
        line.push_back(r.latest.value_or("-"));
        if (held) {
            line.push_back(r.held_back.value_or("-"));
        }
        line.push_back(r.kind);
        table.push_back(std::move(line));
    }
    std::vector<std::size_t> widths(table.front().size(), 0);
    for (const auto& line : table) {
        for (std::size_t i = 0; i < line.size(); ++i) {
            widths[i] = std::max(widths[i], line[i].size());
        }
    }
    std::string out;
    for (std::size_t row = 0; row < table.size(); ++row) {
        std::string text;
        for (std::size_t i = 0; i < table[row].size(); ++i) {
            const bool last = i + 1 == table[row].size();
            const auto width = last ? 0 : widths[i] + 3;
            // Pad before painting: escape codes would count towards the width.
            text += row == 0 ? term::paint_padded(table[row][i], width, term::Style::Header, term::Stream::Out)
                             : std::format("{:<{}}", table[row][i], width);
        }
        out += text + "\n";
    }
    return out;
}

json::Value outdated_message(const OutdatedRow& row) {
    const auto optional = [](const std::optional<std::string>& v) { return v ? json::Value{*v} : json::Value{}; };
    auto out = json::Value{json::Object{}};
    out.set("reason", "outdated-dependency");
    out.set("format_version", 1);
    if (!row.member.empty()) {
        out.set("member", row.member);
    }
    out.set("name", row.name);
    out.set("kind", row.kind);
    out.set("locked", optional(row.locked));
    out.set("compatible", optional(row.compatible));
    out.set("latest", optional(row.latest));
    if (row.held_back) {
        out.set("held_back", *row.held_back);
    }
    return out;
}

Result<std::vector<OutdatedRow>> outdated(const Manifest& root, const std::vector<const Manifest*>& packages,
                                          const OutdatedOptions& options) {
    auto lock = load_lockfile(root.lockfile_path());
    if (!lock) {
        return forward_error(lock);
    }
    // What `cx update` would pick: the same solve, ignoring cx.lock.
    auto update = options.resolve;
    update.update = true;
    auto compatible = solve_versions(root, update);
    if (!compatible) {
        return forward_error(compatible);
    }
    std::map<std::string, registry::Index> indexes; // by URL
    const auto latest =
        [&](const std::string& name, const std::string& url, const std::optional<std::string>& registry,
            bool prerelease) -> Result<std::pair<std::optional<Version>, const std::vector<registry::IndexVersion>*>> {
        auto it = indexes.find(url);
        if (it == indexes.end()) {
            auto opened = open_index(url, registry);
            if (!opened) {
                return forward_error(opened);
            }
            it = indexes.emplace(url, std::move(*opened)).first;
        }
        return it->second.versions(name).transform([&](const std::vector<registry::IndexVersion>* versions) {
            return std::pair{newest(*versions, prerelease), versions};
        });
    };
    // Versions `exclude-newer` or `cooldown` keep out of `cx update`'s choice.
    const auto dates = DateFilter::of(root, options.resolve);
    const auto held_back = [&](const std::vector<registry::IndexVersion>& versions, const OutdatedRow& row,
                               bool prerelease) -> std::optional<std::string> {
        if (!dates.active()) {
            return std::nullopt;
        }
        std::optional<Version> out;
        for (const auto& v : versions) {
            if (v.yanked || (v.version.is_prerelease() && !prerelease) || (out && v.version < *out)) {
                continue;
            }
            const auto text = v.version.to_string();
            if (dates.excludes(v.published, row.locked == text)) {
                out = v.version;
            }
        }
        auto chosen = row.compatible ? Version::parse(*row.compatible) : Result<Version>{fail("")};
        if (!out || (chosen && *out <= *chosen)) {
            return std::nullopt;
        }
        return out->to_string();
    };

    std::vector<OutdatedRow> rows;
    for (const auto* package : packages) {
        const auto member = root.is_workspace_resolution() ? package->name : std::string{};
        // (name, registry URL, registry name, kind), breadth first.
        struct Item {
            std::string name;
            std::string url;
            std::optional<std::string> registry;
            std::string kind;
        };
        std::vector<Item> level;
        std::set<std::string> seen;
        for (const auto& [kind, deps] :
             {std::pair{"normal", &package->dependencies}, std::pair{"build", &package->build_dependencies},
              std::pair{"dev", &package->dev_dependencies}}) {
            for (const auto& dep : *deps) {
                if (dep.kind != Dependency::Kind::Registry) {
                    continue; // git, path, system and vcpkg packages have no registry to compare with
                }
                auto url = registry::registry_url(dep.registry.registry);
                if (!url) {
                    return forward_error(url);
                }
                seen.insert(dep.name);
                level.push_back({dep.name, *url, dep.registry.registry, kind});
            }
        }
        for (unsigned depth = 1; depth <= options.depth && !level.empty(); ++depth) {
            std::vector<Item> next;
            for (const auto& item : level) {
                const auto* locked = lock->find(item.name);
                const auto chosen = compatible->find(item.name);
                OutdatedRow row{.member = member,
                                .name = item.name,
                                .kind = item.kind,
                                .locked = locked != nullptr && !locked->version.empty() ? std::optional{locked->version}
                                                                                        : std::nullopt,
                                .compatible = chosen != compatible->end() ? std::optional{chosen->second.to_string()}
                                                                          : std::nullopt,
                                .latest = std::nullopt};
                const auto is_pre = [](const std::optional<std::string>& v) {
                    auto parsed = v ? Version::parse(*v) : Result<Version>{fail("")};
                    return parsed && parsed->is_prerelease();
                };
                const bool prerelease = is_pre(row.locked) || is_pre(row.compatible);
                auto newest_version = latest(item.name, item.url, item.registry, prerelease);
                if (!newest_version) {
                    return forward_error(newest_version);
                }
                if (newest_version->first) {
                    row.latest = newest_version->first->to_string();
                }
                row.held_back = held_back(*newest_version->second, row, prerelease);
                rows.push_back(std::move(row));
                if (locked == nullptr || depth == options.depth) {
                    continue;
                }
                for (const auto& dep : locked->dependencies) {
                    const auto* entry = lock->find(dep);
                    if (entry == nullptr || !entry->source.starts_with("registry+") || !seen.insert(dep).second) {
                        continue;
                    }
                    const auto url = entry->source.substr(9);
                    next.push_back({dep, url, registry_name_for(url), "transitive"});
                }
            }
            level = std::move(next);
        }
    }
    std::ranges::sort(rows, [](const OutdatedRow& a, const OutdatedRow& b) {
        return std::tuple{a.member, kind_order(a.kind), a.name} < std::tuple{b.member, kind_order(b.kind), b.name};
    });
    return rows;
}

} // namespace cx::discover
