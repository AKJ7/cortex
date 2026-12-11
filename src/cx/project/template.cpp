/**
 * @file template.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading, fetching and rendering project templates (roadmap 54).
 */
#include "cx/project/template.hpp"

#include "cx/fetch/git.hpp"
#include "cx/formats/toml.hpp"
#include "cx/formats/toml_schema.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <system_error>
#include <utility>

namespace cx::templates {
namespace {

using toml_schema::Kind;
using toml_schema::TableView;

/// "https://host/acme/cx-templates.git" -> "cx-templates": the repository's cache name.
std::string repository_name(std::string_view url) {
    auto end = url.find_last_not_of('/');
    auto trimmed = url.substr(0, end == std::string_view::npos ? 0 : end + 1);
    if (trimmed.ends_with(".git")) {
        trimmed.remove_suffix(4);
    }
    const auto slash = trimmed.find_last_of("/:");
    std::string name{slash == std::string_view::npos ? trimmed : trimmed.substr(slash + 1)};
    std::erase_if(name, [](char c) { return !std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_'; });
    return "template-" + (name.empty() ? std::string{"repo"} : name);
}

} // namespace

Result<Template> parse(std::string_view text, const std::filesystem::path& dir) {
    const auto where = (dir / kTemplateFile).string();
    return toml::parse(text, where).and_then([&](const toml::Table& doc) -> Result<Template> {
        auto top =
            TableView::validate(doc, "", {{"template", Kind::Table}, {"placeholders", Kind::Table}}, "template", where);
        if (!top) {
            return forward_error(top);
        }
        Template out{.dir = dir, .description = {}, .exclude = {}, .placeholders = {}};
        if (const auto* table = top->table("template")) {
            auto view = TableView::validate(
                *table, "template", {{"description", Kind::String}, {"exclude", Kind::StringArray}}, "template", where);
            if (!view) {
                return forward_error(view);
            }
            out.description = view->string("description").value_or("");
            out.exclude = view->strings("exclude");
        }
        static const std::set<std::string, std::less<>> kBuiltins{"name", "id", "authors", "year"};
        if (const auto* table = top->table("placeholders")) {
            for (const auto& [name, value] : *table) {
                const auto context = "placeholders." + name;
                if (!is_valid_package_name(name)) {
                    return fail("in `{}`: invalid placeholder name `{}`: use letters, digits, `-` and `_`", where,
                                name);
                }
                if (kBuiltins.contains(name)) {
                    return fail("in `{}`: `{}` is built in; choose another name for `[{}]`", where, name, context);
                }
                if (!value.is_table()) {
                    return fail("in `{}`: `{}` must be a table, e.g. `[{}]` with `prompt` and `default`", where,
                                context, context);
                }
                auto view =
                    TableView::validate(value.as_table(), context,
                                        {{"prompt", Kind::String}, {"default", Kind::String}}, "template", where);
                if (!view) {
                    return forward_error(view);
                }
                out.placeholders.push_back(
                    {.name = name, .prompt = view->string("prompt"), .default_value = view->string("default")});
            }
        }
        std::ranges::sort(out.placeholders, {}, &Placeholder::name);
        return out;
    });
}

Result<Template> load(const std::filesystem::path& dir) {
    const auto file = dir / kTemplateFile;
    if (!fs::exists(file)) {
        return fail("`{}` is not a cx template: it has no `{}`", dir.string(), kTemplateFile);
    }
    return fs::read_file(file).and_then([&](const std::string& text) { return parse(text, dir); });
}

Result<Source> parse_source(std::string_view text, const std::optional<std::string>& tag,
                            const std::optional<std::string>& branch, const std::optional<std::string>& rev) {
    const int refs = (tag ? 1 : 0) + (branch ? 1 : 0) + (rev ? 1 : 0);
    if (refs > 1) {
        return fail("use at most one of `--tag`, `--branch` and `--rev`");
    }
    std::string url{text};
    std::string subdir;
    const bool is_git =
        url.find("://") != std::string::npos || url.ends_with(".git") || url.find(".git?") != std::string::npos;
    if (!is_git) {
        if (refs > 0) {
            return fail("`--tag`, `--branch` and `--rev` only apply to a git template, and `{}` is a directory", text);
        }
        return Source{.dir = std::filesystem::path{url}, .git = {}, .subdir = {}};
    }
    if (const auto query = url.find('?'); query != std::string::npos) {
        const auto params = url.substr(query + 1);
        url.erase(query);
        if (!params.starts_with("dir=") || params.size() == 4) {
            return fail("unknown query `?{}` in the template URL; only `?dir=<subdirectory>` is supported", params);
        }
        subdir = params.substr(4);
        const std::filesystem::path sub{subdir};
        if (sub.is_absolute() || std::ranges::any_of(sub, [](const auto& part) { return part == ".."; })) {
            return fail("`?dir={}` must be a subdirectory of the repository", subdir);
        }
    }
    return Source{.dir = {}, .git = GitSource{.url = url, .tag = tag, .branch = branch, .rev = rev}, .subdir = subdir};
}

Result<std::filesystem::path> fetch(const Source& source) {
    if (source.git.url.empty()) {
        if (!fs::is_directory(source.dir)) {
            return fail("template directory `{}` does not exist", source.dir.string());
        }
        return fs::absolute(source.dir);
    }
    const auto name = repository_name(source.git.url);
    return git::resolve(name, source.git)
        .and_then([&](const std::string& commit) { return git::checkout(name, source.git, commit); })
        .and_then([&](const std::filesystem::path& checkout) -> Result<std::filesystem::path> {
            auto dir = source.subdir.empty() ? checkout : checkout / source.subdir;
            if (!fs::is_directory(dir)) {
                return fail("the template repository `{}` has no directory `{}`", source.git.url, source.subdir);
            }
            return dir;
        })
        .transform_error(context(std::format("failed to fetch the template `{}`", source.git.url)));
}

std::string substitute(std::string_view text, const std::map<std::string, std::string, std::less<>>& values) {
    std::string out;
    out.reserve(text.size());
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto open = text.find("{{", pos);
        if (open == std::string_view::npos) {
            break;
        }
        const auto close = text.find("}}", open + 2);
        if (close == std::string_view::npos) {
            break;
        }
        out.append(text.substr(pos, open - pos));
        const auto key = text.substr(open + 2, close - open - 2);
        if (auto it = values.find(key); it != values.end()) {
            out += it->second;
        } else {
            out.append(text.substr(open, close + 2 - open)); // not ours: another tool's syntax
        }
        pos = close + 2;
    }
    out.append(text.substr(pos));
    return out;
}

Result<std::map<std::string, std::string, std::less<>>>
values(const Template& tmpl, const std::map<std::string, std::string, std::less<>>& builtins,
       const std::map<std::string, std::string, std::less<>>& defines, const std::optional<Ask>& ask) {
    auto out = builtins;
    for (const auto& [key, _] : defines) {
        if (builtins.contains(key)) {
            return fail("`--define {}=...`: `{}` is built in (use `--name` for the package name)", key, key);
        }
        if (!std::ranges::contains(tmpl.placeholders, key, &Placeholder::name)) {
            std::string known;
            for (const auto& p : tmpl.placeholders) {
                known += (known.empty() ? "`" : ", `") + p.name + "`";
            }
            return fail("`--define {}=...`: the template has no placeholder `{}`{}", key, key,
                        known.empty() ? std::string{} : std::format(" (it has {})", known));
        }
    }
    std::vector<std::string> missing;
    for (const auto& placeholder : tmpl.placeholders) {
        if (auto it = defines.find(placeholder.name); it != defines.end()) {
            out[placeholder.name] = it->second;
            continue;
        }
        if (ask) {
            auto answer = (*ask)(placeholder);
            if (answer && !answer->empty()) {
                out[placeholder.name] = std::move(*answer);
                continue;
            }
        }
        if (placeholder.default_value) {
            out[placeholder.name] = *placeholder.default_value;
            continue;
        }
        missing.push_back(placeholder.name);
    }
    if (!missing.empty()) {
        std::string defs;
        for (const auto& name : missing) {
            defs += std::format(" --define {}=<VALUE>", name);
        }
        return fail("the template needs a value for {}; pass{}",
                    missing.size() == 1 ? "`" + missing[0] + "`" : std::format("{} placeholders", missing.size()),
                    defs);
    }
    return out;
}

Result<std::vector<File>> render(const Template& tmpl, const std::map<std::string, std::string, std::less<>>& values) {
    auto files = fs::list_files(tmpl.dir, true);
    if (!files) {
        return forward_error(files);
    }
    std::vector<File> out;
    std::set<std::string> seen;
    for (const auto& file : *files) {
        const auto relative = file.lexically_relative(tmpl.dir).generic_string();
        if (relative == kTemplateFile || relative == ".git" || relative.starts_with(".git/") ||
            std::ranges::any_of(tmpl.exclude,
                                [&](const std::string& glob) { return fs::glob_match(glob, relative); })) {
            continue;
        }
        const auto target = substitute(relative, values);
        const std::filesystem::path target_path{target};
        if (target.empty() || target_path.is_absolute() ||
            std::ranges::any_of(target_path, [](const auto& part) { return part == ".."; })) {
            return fail("the template's file `{}` becomes `{}`, which is outside the new project", relative, target);
        }
        if (!seen.insert(target).second) {
            return fail("two of the template's files become `{}`", target);
        }
        auto content = fs::read_file(file);
        if (!content) {
            return forward_error(content);
        }
        std::error_code ec;
        const auto perms = std::filesystem::status(file, ec).permissions();
        File entry{.path = target_path,
                   .content = {},
                   .binary = content->find('\0') != std::string::npos,
                   .executable = !ec && (perms & std::filesystem::perms::owner_exec) != std::filesystem::perms::none};
        entry.content = entry.binary ? std::move(*content) : substitute(*content, values);
        out.push_back(std::move(entry));
    }
    std::ranges::sort(out, {}, &File::path);
    return out;
}

} // namespace cx::templates
