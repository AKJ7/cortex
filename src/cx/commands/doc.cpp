#include "cx/commands/doc.hpp"

#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/provision.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/layout.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <functional>
#include <ranges>
#include <map>
#include <set>

namespace cx::doc {

namespace {

using std::filesystem::path;

// doxygen-awesome-css, the theme of `cx doc`, pinned like every download.
constexpr std::string_view kThemeVersion = "2.3.4";
constexpr std::string_view kThemeUrl =
    "https://raw.githubusercontent.com/jothepro/doxygen-awesome-css/v2.3.4/doxygen-awesome.css";
constexpr std::string_view kThemeSha256 = "833ec6e68a7f636a0052f74570ea57b9076f3e8cffc75c1c4e6839a9d2d195cb";

constexpr std::array kDocExtensions{".h", ".hh", ".hpp", ".hxx", ".h++", ".inl", ".ipp", ".tpp", ".c",
                                    ".cc", ".cpp", ".cxx", ".c++", ".cppm", ".ixx", ".md"};

/// The theme stylesheet in the cache, downloaded once. Without it, Doxygen's own style is used.
std::optional<path> theme() {
    auto cache = fs::cache_dir();
    if (!cache) {
        return std::nullopt;
    }
    const auto file = *cache / "doxygen-awesome" / kThemeVersion / "doxygen-awesome.css";
    if (auto text = fs::read_file(file); text && sha256_hex(*text) == kThemeSha256) {
        return file;
    }
    if (http::offline()) {
        return std::nullopt;
    }
    auto response = http::get({.url = std::string{kThemeUrl}});
    if (!response || !response->ok() || sha256_hex(response->body) != kThemeSha256) {
        term::warn("could not download the doxygen-awesome-css theme; using Doxygen's default style");
        return std::nullopt;
    }
    if (!fs::write_file(file, response->body)) {
        return std::nullopt;
    }
    return file;
}

/// A Doxyfile value in quotes (Doxygen has no escape for `"`).
std::string value(std::string_view text) {
    std::string out = "\"";
    for (char c : text) {
        out += c == '"' ? '\'' : c;
    }
    return out + "\"";
}

std::string upper_id(std::string_view name) {
    auto id = to_identifier(name);
    std::ranges::transform(id, id.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return id;
}

/// A package's Doxygen tag file, which its dependents link to.
path tag_file(const path& doc_dir, std::string_view name) {
    const auto file_name = package_file_name(name);
    return doc_dir / file_name / (file_name + ".tag");
}

/// Whether `dir` holds a public include directory (a library's interface).
bool has_include(const Manifest& m) { return fs::is_directory(m.root / "include"); }

/// The directories Doxygen reads for a package.
std::vector<path> input_dirs(const Manifest& m, const Options& options) {
    std::vector<path> out;
    if (has_include(m)) {
        out.push_back(m.root / "include");
    }
    // Private items live in src/; a binary has nothing else to show.
    if ((options.private_items || !has_include(m)) && fs::is_directory(m.root / "src")) {
        out.push_back(m.root / "src");
    }
    return out;
}

std::string html_escape(std::string_view text) {
    std::string out;
    for (char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    }
    return out;
}

/// What a package's documentation depends on: its configuration, every input file and
/// the tag files of its dependencies. Equal stamps mean the docs are up to date.
Result<std::string> stamp(const Unit& unit, const std::string& config, const path& doc_dir,
                          const Options& options, const path& doxygen) {
    const auto& m = *unit.manifest;
    std::string text = std::format("doxygen {}\n{}\n", doxygen.generic_string(), config);
    std::vector<path> files;
    // With its own Doxyfile, a package documents what its INPUT says (cortex: its book).
    auto inputs = input_dirs(m, options);
    if (auto own = fs::read_file(m.root / "Doxyfile")) {
        if (auto listed = doxyfile_inputs(*own); !listed.empty()) {
            inputs.clear();
            for (const auto& item : listed) {
                inputs.push_back(item.is_absolute() ? item : m.root / item);
            }
        }
    }
    for (const auto& dir : inputs) {
        if (fs::is_regular_file(dir)) {
            files.push_back(dir);
            continue;
        }
        if (!fs::is_directory(dir)) {
            continue; // Doxygen warns about it
        }
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(dir, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            if (it->is_regular_file(ec) &&
                std::ranges::contains(kDocExtensions, it->path().extension().string())) {
                files.push_back(it->path());
            }
        }
        if (ec) {
            return fail("could not read `{}`: {}", dir.string(), ec.message());
        }
    }
    for (std::string_view extra : {"README.md", "Doxyfile"}) {
        if (fs::is_regular_file(m.root / extra)) {
            files.push_back(m.root / extra);
        }
    }
    std::ranges::sort(files);
    for (const auto& dep : unit.dependencies) {
        files.push_back(tag_file(doc_dir, dep));
    }
    for (const auto& file : files) {
        auto content = fs::read_file(file);
        if (!content) {
            return forward_error(content);
        }
        text += std::format("{} {}\n", file.generic_string(), fs::hex(fs::fnv1a(*content)));
    }
    return fs::hex(fs::fnv1a(text));
}

} // namespace

std::vector<path> doxyfile_inputs(std::string_view text) {
    std::vector<path> out;
    bool continued = false;
    for (std::string_view line : text | std::views::split('\n') | std::views::transform([](auto r) {
                                     return std::string_view{r.begin(), r.end()};
                                 })) {
        std::string_view values;
        if (continued) {
            values = line;
        } else {
            const auto start = line.find_first_not_of(" \t");
            if (start == std::string_view::npos || !line.substr(start).starts_with("INPUT")) {
                continue;
            }
            auto rest = line.substr(start + 5);
            const auto op = rest.find_first_not_of(" \t");
            if (op == std::string_view::npos || (rest[op] != '=' && !rest.substr(op).starts_with("+="))) {
                continue; // INPUT_ENCODING and the like
            }
            values = rest.substr(op + (rest[op] == '=' ? 1 : 2));
        }
        continued = values.ends_with('\\');
        if (continued) {
            values.remove_suffix(1);
        }
        for (auto word : values | std::views::split(' ')) {
            std::string item{word.begin(), word.end()};
            std::erase_if(item, [](char c) { return c == '"' || c == '\t' || c == '\r'; });
            if (!item.empty()) {
                out.emplace_back(item);
            }
        }
    }
    return out;
}

bool doxyfile_uses_clang(std::string_view text) {
    bool on = false;
    for (const auto part : text | std::views::split('\n')) {
        std::string line{part.begin(), part.end()};
        std::erase_if(line, [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '"'; });
        constexpr std::string_view kKey = "CLANG_ASSISTED_PARSING=";
        if (line.starts_with(kKey)) {
            const auto value = std::string_view{line}.substr(kKey.size());
            on = value.starts_with("YES") || value.starts_with("yes") || value.starts_with("1") ||
                 value.starts_with("true") || value.starts_with("TRUE");
        }
    }
    return on;
}

std::vector<Unit> plan(const Resolution& resolution, const std::vector<std::string>& roots,
                       const Manifest* root_manifest, const Options& options) {
    // Normal dependencies only, as `cargo doc`: dev- and build-dependencies aren't part
    // of the API.
    const auto direct = [&](const std::string& name) -> std::vector<std::string> {
        if (root_manifest != nullptr && name == root_manifest->name) {
            return resolution.root_dependencies;
        }
        const auto* pkg = resolution.find(name);
        return pkg != nullptr ? pkg->dependencies : std::vector<std::string>{};
    };
    const auto is_cx = [&](const std::string& name) {
        if (root_manifest != nullptr && name == root_manifest->name) {
            return true;
        }
        const auto* pkg = resolution.find(name);
        return pkg != nullptr && pkg->kind == ResolvedPackage::Kind::Native && pkg->manifest;
    };
    // Every cx package each one needs, through any kind of package in between.
    std::map<std::string, std::set<std::string>> closure;
    const std::function<const std::set<std::string>&(const std::string&)> needs =
        [&](const std::string& name) -> const std::set<std::string>& {
        if (auto it = closure.find(name); it != closure.end()) {
            return it->second;
        }
        auto& out = closure[name]; // cycles are an error after solving, so none here
        for (const auto& dep : direct(name)) {
            if (is_cx(dep)) {
                out.insert(dep);
            }
            const auto& more = needs(dep);
            out.insert(more.begin(), more.end());
        }
        return out;
    };
    std::set<std::string> wanted(roots.begin(), roots.end());
    if (!options.no_deps) {
        for (const auto& root : roots) {
            const auto& deps = needs(root);
            wanted.insert(deps.begin(), deps.end());
        }
    }
    const auto unit_for = [&](const Manifest& m, std::vector<std::string> features) {
        Unit unit{.manifest = &m,
                  .features = std::move(features),
                  .dependencies = {},
                  .root = std::ranges::contains(roots, m.name),
                  .modules = m.import_std};
        if (auto layout = scan_layout(m)) {
            add_optional_module_units(*layout, m, unit.features);
            unit.modules = unit.modules || !layout->module_units.empty();
        }
        for (const auto& dep : needs(m.name)) {
            if (wanted.contains(dep)) {
                unit.dependencies.push_back(dep);
            }
        }
        return unit;
    };
    // resolution.packages is in dependency order; the root package comes last.
    std::vector<Unit> out;
    for (const auto& pkg : resolution.packages) {
        if (wanted.contains(pkg.name) && is_cx(pkg.name) && pkg.manifest) {
            out.push_back(unit_for(*pkg.manifest, pkg.features));
        }
    }
    if (root_manifest != nullptr && wanted.contains(root_manifest->name)) {
        out.push_back(unit_for(*root_manifest, resolution.root_features));
    }
    return out;
}

namespace {

/**
 * Whether the package's Doxyfile asks for Clang's parser and its sources use modules. Clang reads a
 * module's BMI only when the very same Clang wrote it, which is never the one inside Doxygen; without
 * the BMIs it fails on every file. Doxygen's own parser knows modules.
 */
bool clang_parser_off(const Unit& unit) {
    if (!unit.modules) {
        return false;
    }
    const auto own = fs::read_file(unit.manifest->root / "Doxyfile");
    return own && doxyfile_uses_clang(*own);
}

} // namespace

std::string doxyfile(const Unit& unit, const path& doc_dir, const Options& options, const std::optional<path>& css) {
    const auto& m = *unit.manifest;
    std::string config = std::format("# Generated by `cx doc` for {} v{}.\n", m.name, m.version);
    if (fs::is_regular_file(m.root / "Doxyfile")) {
        // The package's Doxyfile decides everything but what follows it.
        config += std::format("@INCLUDE = {}\n", value((m.root / "Doxyfile").generic_string()));
    } else {
        config += std::format("PROJECT_NAME = {}\nPROJECT_NUMBER = {}\n", value(m.name), value(m.version));
        if (m.description) {
            config += std::format("PROJECT_BRIEF = {}\n", value(*m.description));
        }
        std::string inputs;
        for (const auto& dir : input_dirs(m, options)) {
            inputs += " " + value(dir.generic_string());
        }
        if (fs::is_regular_file(m.root / "README.md")) {
            inputs += " " + value((m.root / "README.md").generic_string());
            config += std::format("USE_MDFILE_AS_MAINPAGE = {}\n", value((m.root / "README.md").generic_string()));
        }
        config += "INPUT =" + inputs + "\n";
        config += "RECURSIVE = YES\nFILE_PATTERNS = *.h *.hh *.hpp *.hxx *.h++ *.inl *.ipp *.tpp *.c *.cc *.cpp "
                  "*.cxx *.c++ *.cppm *.ixx *.md\n";
        config += std::format("STRIP_FROM_PATH = {}\n", value(m.root.generic_string()));
        if (has_include(m)) {
            config += std::format("STRIP_FROM_INC_PATH = {}\n", value((m.root / "include").generic_string()));
        }
        // Everything public, documented or not (as rustdoc shows every `pub` item).
        config += "EXTRACT_ALL = YES\nJAVADOC_AUTOBRIEF = YES\nWARN_IF_UNDOCUMENTED = NO\n";
        config += std::format("EXTRACT_PRIVATE = {0}\nEXTRACT_STATIC = {0}\nEXTRACT_ANON_NSPACES = {0}\n",
                              options.private_items ? "YES" : "NO");
        config += "GENERATE_LATEX = NO\nGENERATE_TREEVIEW = YES\n";
        if (css) {
            config += std::format("HTML_EXTRA_STYLESHEET = {}\nHTML_COLORSTYLE = LIGHT\n",
                                  value(css->generic_string()));
        }
    }
    if (clang_parser_off(unit)) {
        config += "CLANG_ASSISTED_PARSING = NO\n";
    }
    // As built: the enabled features, and the export macro of compiled libraries.
    std::string defines = std::format(" {}_EXPORT= {}_NO_EXPORT=", upper_id(m.name), upper_id(m.name));
    for (const auto& feature : unit.features) {
        defines += std::format(" {}=1", feature_macro(m.name, feature));
    }
    config += "ENABLE_PREPROCESSING = YES\nMACRO_EXPANSION = YES\nEXPAND_ONLY_PREDEF = YES\n";
    config += "PREDEFINED +=" + defines + "\n";
    // Links to the dependencies' pages, which are next to this package's.
    const auto out_dir = doc_dir / package_file_name(m.name);
    config += std::format("GENERATE_TAGFILE = {}\n", value(tag_file(doc_dir, m.name).generic_string()));
    std::string tags;
    for (const auto& dep : unit.dependencies) {
        tags += " " + value(std::format("{}=../{}", tag_file(doc_dir, dep).generic_string(), package_file_name(dep)));
    }
    config += "TAGFILES =" + tags + "\n";
    // Dependencies' warnings are their authors' business (as Cargo caps their lints).
    config += std::format("WARNINGS = {}\n", unit.root ? "YES" : "NO");
    config += std::format("OUTPUT_DIRECTORY = {}\nHTML_OUTPUT = .\nGENERATE_HTML = YES\nQUIET = YES\n",
                          value(out_dir.generic_string()));
    return config;
}

std::string entry_toml(const Entry& entry) {
    std::string out = std::format("# Written by `cx doc`.\nname = {}\nversion = {}\n", toml::quote(entry.name),
                                  toml::quote(entry.version));
    if (entry.description) {
        out += std::format("description = {}\n", toml::quote(*entry.description));
    }
    return out + std::format("root = {}\n", entry.root ? "true" : "false");
}

Result<Entry> parse_entry(std::string_view text) {
    return toml::parse(text, ".cx-doc.toml").and_then([](const toml::Table& table) -> Result<Entry> {
        const auto string = [&](std::string_view key) -> std::optional<std::string> {
            const auto* v = toml::find(table, key);
            return v != nullptr && v->is_string() ? std::optional{v->as_string()} : std::nullopt;
        };
        const auto* root = toml::find(table, "root");
        auto name = string("name");
        auto version = string("version");
        if (!name || !version) {
            return fail("a `.cx-doc.toml` needs `name` and `version`");
        }
        return Entry{.name = std::move(*name), .version = std::move(*version), .description = string("description"),
                     .root = root != nullptr && root->is_bool() && root->as_bool()};
    });
}

std::string index_html(std::vector<Entry> entries) {
    std::ranges::sort(entries, {}, [](const Entry& e) { return std::pair{!e.root, e.name}; });
    std::string items;
    for (const auto& e : entries) {
        items += std::format("    <li><a href=\"{}/index.html\">{}</a> <span>v{}</span>{}{}</li>\n",
                             package_file_name(e.name), html_escape(e.name), html_escape(e.version),
                             e.root ? "" : " <em>dependency</em>",
                             e.description ? " &mdash; " + html_escape(*e.description) : "");
    }
    return std::format(R"(<!DOCTYPE html>
<!-- Generated by `cx doc`. -->
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Documentation</title>
  <style>
    body {{ font-family: system-ui, sans-serif; max-width: 48rem; margin: 3rem auto; padding: 0 1rem; line-height: 1.5; }}
    li {{ margin: 0.3rem 0; }} span, em {{ color: #666; }} em {{ font-size: 0.85em; }}
  </style>
</head>
<body>
  <h1>Documentation</h1>
  <ul>
{}  </ul>
</body>
</html>
)",
                       items);
}

Result<Generated> generate(const std::vector<Unit>& units, const path& target_dir, const Options& options) {
    const auto doc_dir = target_dir / "doc";
    const auto config_dir = target_dir / "cx" / "doc";
    auto doxygen = provision::require(provision::Tool::Doxygen);
    if (!doxygen) {
        return forward_error(doxygen);
    }
    const auto css = theme();
    Generated out;
    for (const auto& unit : units) {
        const auto& m = *unit.manifest;
        const auto config = doxyfile(unit, doc_dir, options, css);
        const auto out_dir = doc_dir / package_file_name(m.name);
        const auto stamp_file = out_dir / ".cx-doc.stamp";
        auto current = stamp(unit, config, doc_dir, options, doxygen->program);
        if (!current) {
            return forward_error(current);
        }
        if (auto previous = fs::read_file(stamp_file);
            previous && *previous == *current && fs::exists(out_dir / "index.html")) {
            continue; // fresh
        }
        term::status("Documenting", "{} v{} ({})", m.name, m.version, m.root.string());
        if (clang_parser_off(unit)) {
            term::note(std::format("`CLANG_ASSISTED_PARSING` in `{}` is off for this run: Doxygen's Clang can't read "
                                   "C++20 modules, and its own parser can",
                                   (m.root / "Doxyfile").string()));
        }
        const auto file = config_dir / std::format("Doxyfile-{}", package_file_name(m.name));
        // Doxygen leaves the pages of what is gone (say, private items from an earlier
        // `--document-private-items`), so start from an empty directory.
        (void)fs::remove_all(out_dir);
        auto done = fs::create_directories(out_dir)
                        .and_then([&] { return fs::write_if_changed(file, config); })
                        .and_then([&](bool) {
                            return process::run_checked({doxygen->program.string(), file.string()},
                                                        {.cwd = m.root, .stdout_to_stderr = true});
                        })
                        .and_then([&](const process::Output&) -> Result<void> {
                            if (!fs::exists(out_dir / "index.html")) {
                                return fail("Doxygen did not write `{}`; check the HTML settings of `{}`",
                                            (out_dir / "index.html").string(), (m.root / "Doxyfile").string());
                            }
                            return {};
                        })
                        .and_then([&] { return fs::write_file(stamp_file, *current); })
                        .and_then([&] {
                            const Entry entry{.name = m.name, .version = m.version, .description = m.description,
                                              .root = unit.root};
                            return fs::write_file(out_dir / ".cx-doc.toml", entry_toml(entry));
                        });
        if (!done) {
            return forward_error(done);
        }
        ++out.documented;
    }
    std::size_t roots = 0;
    for (const auto& unit : units) {
        if (unit.root) {
            ++roots;
            out.index = out.index.empty() ? doc_dir / package_file_name(unit.manifest->name) / "index.html" : out.index;
        }
    }
    if (roots != 1) {
        out.index = doc_dir / "index.html";
    }
    // Every package documented so far, not just this run's; a package documented
    // now as a dependency stays listed as the project's if it was one before.
    std::map<std::string, Entry> entries;
    std::error_code ec;
    for (const auto& dir : std::filesystem::directory_iterator(doc_dir, ec)) {
        if (auto text = fs::read_file(dir.path() / ".cx-doc.toml");
            text && fs::exists(dir.path() / "index.html")) {
            if (auto entry = parse_entry(*text);
                entry && package_file_name(entry->name) == dir.path().filename().string()) {
                entries.insert_or_assign(entry->name, std::move(*entry));
            }
        }
    }
    for (const auto& unit : units) {
        auto& entry = entries[unit.manifest->name];
        const bool was_root = entry.root;
        entry = Entry{.name = unit.manifest->name, .version = unit.manifest->version,
                      .description = unit.manifest->description, .root = unit.root || was_root};
    }
    std::vector<Entry> list;
    for (auto& [_, entry] : entries) {
        list.push_back(std::move(entry));
    }
    return fs::write_if_changed(doc_dir / "index.html", index_html(std::move(list))).transform([&](bool) {
        return std::move(out);
    });
}

} // namespace cx::doc
