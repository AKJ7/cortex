#include "cx/commands/audit.hpp"

#include "cx/formats/toml.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>

namespace cx::audit {

using toml_schema::Kind;
using toml_schema::TableView;

Result<Advisory> parse_advisory(std::string_view text, std::string_view source) {
    return toml::parse(text, source).and_then([&](const toml::Table &doc) -> Result<Advisory> {
        const auto *advisory = toml::find(doc, "advisory");
        if (advisory == nullptr || !advisory->is_table()) {
            return fail("{}: an advisory needs an [advisory] table", source);
        }
        auto info = TableView::validate(advisory->as_table(), "advisory",
                                        {{"id", Kind::String},
                                         {"package", Kind::String},
                                         {"title", Kind::String},
                                         {"url", Kind::String},
                                         {"date", Kind::String},
                                         {"informational", Kind::String},
                                         {"withdrawn", Kind::String},
                                         {"description", Kind::String}},
                                        "advisory", source);
        if (!info) {
            return forward_error(info);
        }
        Advisory out;
        out.file = std::string{source};
        out.id = info->string("id").value_or("");
        out.package = info->string("package").value_or("");
        out.title = info->string("title").value_or("");
        out.url = info->string("url");
        out.informational = info->string("informational");
        out.withdrawn = info->get("withdrawn") != nullptr;
        if (out.id.empty() || out.package.empty()) {
            return fail("{}: an advisory needs `advisory.id` and `advisory.package`", source);
        }
        const auto *versions = toml::find(doc, "versions");
        if (versions == nullptr || !versions->is_table()) {
            return fail("{}: advisory `{}` needs a [versions] table with `affected`", source, out.id);
        }
        auto ranges =
            TableView::validate(versions->as_table(), "versions",
                                {{"affected", Kind::StringArray}, {"patched", Kind::StringArray}}, "advisory", source);
        if (!ranges) {
            return forward_error(ranges);
        }
        out.affected_text = ranges->strings("affected");
        out.patched = ranges->strings("patched");
        for (const auto &requirement : out.affected_text) {
            auto set = VersionSet::parse_requirement(requirement);
            if (!set) {
                return fail("{}: advisory `{}`: invalid range `{}`: {}", source, out.id, requirement,
                            set.error().message());
            }
            out.affected.push_back(std::move(*set));
        }
        if (out.affected.empty()) {
            return fail("{}: advisory `{}` lists no `affected` versions", source, out.id);
        }
        return out;
    });
}

Result<std::vector<Advisory>> load_database(const std::filesystem::path &dir) {
    if (!fs::is_directory(dir)) {
        return fail("the advisory database `{}` is not a directory", dir.string());
    }
    return fs::list_files(dir, true).and_then([&](const std::vector<std::filesystem::path> &files) {
        std::vector<Advisory> out;
        for (const auto &file : files) {
            const auto relative = file.lexically_relative(dir).generic_string();
            if (file.extension() != ".toml" || relative.starts_with(".git/")) {
                continue;
            }
            auto parsed = fs::read_file(file).and_then(
                [&](const std::string &text) { return parse_advisory(text, file.string()); });
            if (!parsed) {
                return Result<std::vector<Advisory>>{std::unexpected(std::move(parsed).error())};
            }
            out.push_back(std::move(*parsed));
        }
        return Result<std::vector<Advisory>>{std::move(out)};
    });
}

bool affects(const Advisory &advisory, const Version &version) {
    return !advisory.withdrawn &&
           std::ranges::any_of(advisory.affected, [&](const VersionSet &set) { return set.contains(version); });
}

std::vector<Finding> check(const Lockfile &lock, const std::vector<Advisory> &advisories) {
    std::vector<Finding> out;
    for (const auto &pkg : lock.packages) {
        auto version = Version::parse(pkg.version);
        if (!version) {
            continue;
        }
        for (const auto &advisory : advisories) {
            if (advisory.package == pkg.name && affects(advisory, *version)) {
                out.push_back({&pkg, &advisory});
            }
        }
    }
    std::ranges::sort(out, [](const Finding &a, const Finding &b) {
        return std::pair{a.package->name, a.advisory->id} < std::pair{b.package->name, b.advisory->id};
    });
    return out;
}

} // namespace cx::audit
