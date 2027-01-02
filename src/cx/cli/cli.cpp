/**
 * @file cli.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The command table and the implementation of every `cx` command.
 */
#include "cx/cli/cli.hpp"

#include "cx/buildsys/build.hpp"
#include "cx/buildsys/build_lock.hpp"
#include "cx/buildsys/build_model.hpp"
#include "cx/buildsys/build_output.hpp"
#include "cx/buildsys/build_script.hpp"
#include "cx/buildsys/cache.hpp"
#include "cx/buildsys/check.hpp"
#include "cx/buildsys/cmake_gen.hpp"
#include "cx/buildsys/cmake_provider.hpp"
#include "cx/buildsys/compilers.hpp"
#include "cx/buildsys/conan_xmake.hpp"
#include "cx/buildsys/firmware.hpp"
#include "cx/buildsys/install.hpp"
#include "cx/buildsys/lints.hpp"
#include "cx/buildsys/ninja_gen.hpp"
#include "cx/buildsys/provision.hpp"
#include "cx/buildsys/reproducible.hpp"
#include "cx/buildsys/std_module.hpp"
#include "cx/buildsys/target_preset.hpp"
#include "cx/buildsys/toolchain.hpp"
#include "cx/cli/args.hpp"
#include "cx/cli/command_docs.hpp"
#include "cx/cli/completions.hpp"
#include "cx/cli/external.hpp"
#include "cx/cli/manpages.hpp"
#include "cx/cli/markup.hpp"
#include "cx/cli/mcp.hpp"
#include "cx/cli/messages.hpp"
#include "cx/commands/audit.hpp"
#include "cx/commands/bench.hpp"
#include "cx/commands/coverage.hpp"
#include "cx/commands/discover.hpp"
#include "cx/commands/dist.hpp"
#include "cx/commands/doc.hpp"
#include "cx/commands/hygiene.hpp"
#include "cx/commands/index_tools.hpp"
#include "cx/commands/inspect.hpp"
#include "cx/commands/policy.hpp"
#include "cx/commands/sbom.hpp"
#include "cx/commands/self_update.hpp"
#include "cx/commands/semver_check.hpp"
#include "cx/commands/skills.hpp"
#include "cx/commands/test_runner.hpp"
#include "cx/commands/tools.hpp"
#include "cx/commands/tree.hpp"
#include "cx/commands/upgrade.hpp"
#include "cx/commands/vendor.hpp"
#include "cx/commands/watch.hpp"
#include "cx/commands/why_settings.hpp"
#include "cx/config/config.hpp"
#include "cx/config/credential.hpp"
#include "cx/fetch/git.hpp"
#include "cx/fetch/http.hpp"
#include "cx/formats/archive.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/signing.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/cfg.hpp"
#include "cx/project/importer.hpp"
#include "cx/project/layout.hpp"
#include "cx/project/manifest.hpp"
#include "cx/project/manifest_edit.hpp"
#include "cx/project/scaffold.hpp"
#include "cx/project/script.hpp"
#include "cx/project/workspace.hpp"
#include "cx/registry/binary.hpp"
#include "cx/registry/file_list.hpp"
#include "cx/registry/index.hpp"
#include "cx/registry/index_import.hpp"
#include "cx/registry/outside.hpp"
#include "cx/registry/publish.hpp"
#include "cx/registry/search.hpp"
#include "cx/registry/server.hpp"
#include "cx/registry/trusted_publishing.hpp"
#include "cx/resolve/resolver.hpp"
#include "cx/support/diagnostic.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/suggest.hpp"
#include "cx/support/term.hpp"
#include "cx/support/time.hpp"
#include "cx/support/version.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <set>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>

namespace cx::cli {
namespace {

using args::Command;
using args::Complete;
using args::Matches;
using args::Option;
using args::Positional;
using std::filesystem::path;

// --- shared options -------------------------------------------------------

/** @brief `option` with the values a shell completes for it. */
Option choices(Option option, std::vector<std::string> values) {
    option.choices = std::move(values);
    return option;
}

/** @brief `option` with what else a shell completes for its value. */
Option completing(Option option, Complete kind) {
    option.complete = kind;
    return option;
}

/** @brief An argument with the values a shell completes for it. */
Positional choices(Positional positional, std::vector<std::string> values) {
    positional.choices = std::move(values);
    return positional;
}

/** @brief An argument with what a shell completes for it. */
Positional completing(Positional positional, Complete kind) {
    positional.complete = kind;
    return positional;
}

/** @brief `option` with more than its help says, for `--help`, the man pages and the reference. */
Option detailed(Option option, std::string details) {
    option.details = std::move(details);
    return option;
}

/** @brief A command whose arguments after its positionals are completed as `kind`. */
Command trailing(Command command, Complete kind) {
    command.trailing_complete = kind;
    return command;
}

/** @brief A command that takes names after its positionals, between its options, completed as `kind`. */
Command trailing_names(Command command, Complete kind) {
    command.trailing_complete = kind;
    command.trailing_names = true;
    return command;
}

const Option kQuiet{"quiet", 'q', "", "Do not print cx status messages"};
const Option kVerbose{"verbose", 'v', "", "Print the commands cx runs and full CMake output"};
const Option kColor =
    choices({"color", 0, "WHEN", "Use colors: auto (default), always or never"}, {"auto", "always", "never"});
const Option kRelease{"release", 'r', "", "Build with optimizations (the `release` profile)"};
const Option kProfile =
    detailed(completing({"profile", 0, "NAME", "Build with the given profile (default: `debug`)"}, Complete::Profile),
             "Output goes to `target/<NAME>/`. See [Profiles](../profiles.md).");
const Option kPlatform =
    detailed({"target", 0, "TRIPLE", "Cross-compile for `[target.<TRIPLE>]` (output in target/<TRIPLE>/)"},
             "See [Toolchains](../toolchains.md).");
const Option kJobs{"jobs", 'j', "N", "Number of parallel jobs (default: `build.jobs`, else the number of CPUs)"};
const Option kLocked{"locked", 0, "", "Fail if cx.lock needs to change"};
const Option kIndexDir = completing({"index", 0, "DIR", "The index directory (default: .)"}, Complete::Dir);
const Option kDenyWarnings = detailed(
    {"deny-warnings", 0, "", "Treat the package's warnings as errors (also CX_DENY_WARNINGS=1)"},
    "Dependencies are never compiled with warnings. See [Warnings and lints](../profiles.md#warnings-and-lints).");
// `cx test --coverage` and `cx run --coverage`.
const Option kCoverage =
    detailed({"coverage", 0, "", "Build with the `coverage` profile and measure the package's own code"},
             "Builds into `target/coverage/`, runs, then prints the coverage. See "
             "[Coverage and fuzzing](../testing.md#coverage).");
const Option kCoverageReport =
    detailed(choices({"report", 0, "KIND", "With --coverage: `summary` (default), `html`, `lcov` or `cobertura`"},
                     {"summary", "html", "lcov", "cobertura"}),
             "`html` is written to `target/coverage/report/`, `lcov` to `target/coverage/lcov.info` and `cobertura` "
             "to `target/coverage/cobertura.xml`.");
const Option kCoverageOutput = completing(
    {"output", 0, "PATH", "With --report: where to write it (default: in target/coverage/)"}, Complete::File);
const Option kCoverageDeps{"include-deps", 0, "", "With --coverage: measure the dependencies too"};
const Option kOffline{"offline", 0, "", "Never use the network; use cached registry data and git clones"};
const Option kFeatures = detailed(
    completing({"features", 'F', "LIST", "Features to enable (comma-separated, repeatable)", true}, Complete::Feature),
    "See [Features](../features.md).");
const Option kNoDefaultFeatures{"no-default-features", 0, "", "Do not enable the `default` feature"};
const Option kAllFeatures{"all-features", 0, "", "Enable every feature"};

const Option kPackage =
    detailed(completing({"package", 'p', "NAME", "In a workspace: only this member"}, Complete::Member),
             "See [Workspaces](../workspaces.md).");
/// `cx package` and `cx publish`: several members, in dependency order.
const Option kPackages =
    detailed(completing({"package", 'p', "NAME", "In a workspace: this member (repeatable)", true}, Complete::Member),
             "Several members are taken in dependency order. See "
             "[Publishing a workspace](../publishing.md#publishing-a-workspace).");
const Option kPublishWorkspace{"workspace", 0, "",
                               "In a workspace: every member, without those with `publish = false`"};
const Option kWorkspace{"workspace", 0, "", "In a workspace: every member, even inside a member's directory"};

/// Options of commands that build or inspect the package with a feature selection.
// On `cx check`, `cx build` and `cx test`.
const Option kUnusedDeps =
    detailed({"unused-deps", 0, "", "Warn about dependencies none of the package's files include"},
             "See [Unused dependencies](../dev-tools.md#unused-dependencies).");
const Option kEachFeature = detailed(
    {"each-feature", 0, "", "Build once per feature on its own, plus with none and all (in target/cx-features/)"},
    "See [Feature combinations](../dev-tools.md#feature-combinations).");
const Option kFeaturePowerset{"feature-powerset", 0, "",
                              "Build once per combination of features (in target/cx-features/)"};
const Option kFeatureDepth{"depth", 0, "N", "With --feature-powerset: combine at most N features"};

const Option kMessageFormat = detailed(
    choices({"message-format", 0, "FMT", "`human` (default) or `json`: JSON lines on stdout"}, {"human", "json"}),
    "See [Build output and JSON](../output.md).");

std::vector<Option> with_features(std::vector<Option> options) {
    options.insert(options.end(), {kFeatures, kNoDefaultFeatures, kAllFeatures, kPackage, kWorkspace, kMessageFormat});
    return options;
}

std::vector<Option> with_common(std::vector<Option> options) {
    options.push_back(kQuiet);
    options.push_back(kVerbose);
    options.push_back(kColor);
    options.push_back(kOffline);
    return options;
}

std::vector<Option> scaffold_options() {
    return with_common({
        {"lib", 0, "", "Create a library package (default: binary)"},
        {"bin", 0, "", "Create a binary package"},
        {"c", 0, "", "Create a C package instead of C++"},
        {"std", 0, "N", "Language standard (default: C++23 / C17)"},
        detailed({"modules", 0, "", "Use C++ modules and `import std;` instead of headers (C++23 or newer)"},
                 "A module interface in `src/` and `import-std = true`; warns when the compiler found can't "
                 "`import std`. See [C++20 modules](../modules.md#import-std)."),
        {"name", 0, "NAME", "Package name (default: the directory name)"},
        choices({"vcs", 0, "VCS", "Initialize a version control repository: git (default) or none"}, {"git", "none"}),
        choices({"author-from", 0, "SOURCE",
                 "Fill in `package.authors`: auto (default: from git, if it knows you), git or none"},
                {"auto", "git", "none"}),
    });
}

/// `cx new` can start from a template.
std::vector<Option> new_options() {
    auto options = scaffold_options();
    options.insert(options.end(),
                   {detailed(completing({"template", 0, "SOURCE",
                                         "Start from a template: a directory, a git URL (`?dir=` for a subdirectory) "
                                         "or a name from `[templates]`"},
                                        Complete::Dir),
                             "Or one of cx's own: `embedded-cortex-m`. See "
                             "[Project templates](../getting-started.md#project-templates)."),
                    {"define", 'D', "KEY=VALUE", "With --template: a placeholder's value (repeatable)", true},
                    {"tag", 0, "TAG", "With a git --template: the tag to use"},
                    {"branch", 0, "BRANCH", "With a git --template: the branch to use"},
                    {"rev", 0, "REV", "With a git --template: the commit to use"}});
    return options;
}

/// `cx init` also imports an existing build.
std::vector<Option> init_options() {
    auto options = scaffold_options();
    options.push_back(
        detailed(completing({"from", 0, "FILE",
                             "Draft cx.toml from an existing CMakeLists.txt or vcpkg.json (repeatable: both)", true},
                            Complete::File),
                 "See [Importing an existing project](../importing.md)."));
    options.push_back({"dry-run", 0, "", "With --from: print the cx.toml instead of writing it"});
    options.push_back({"cmake-preset", 0, "",
                       "Keep the CMake build: add a `cx` preset to CMakePresets.json that gets cx.toml's dependencies "
                       "from cx (and a cx.toml with `build = \"cmake\"` if there is none)"});
    return options;
}

// --- helpers --------------------------------------------------------------

std::string bold(std::string_view text) { return term::paint(text, term::Style::Bold, term::Stream::Out); }
std::string dim(std::string_view text) { return term::paint(text, term::Style::Dim, term::Stream::Out); }

/// "\"x\"" -> "x"; anything else unchanged.
std::string trim_quotes(const std::string& text) {
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
        return text.substr(1, text.size() - 2);
    }
    return text;
}

Result<Project> load_project() { return fs::current_path().and_then(find_project); }

/// The package a command that edits or publishes one package works on.
Result<Manifest> current_package(const Project& project, std::string_view command) {
    if (!project.package) {
        return fail("`cx {}` works on one package, and `{}` is a virtual workspace; run it in a member's directory",
                    command, project.workspace->root.string());
    }
    return *project.package;
}

Result<Manifest> load_current(std::string_view command) {
    return load_project().and_then([&](const Project& p) { return current_package(p, command); });
}

template <typename T>
Result<T> parse_number(const std::string& text, std::string_view option) {
    T value{};
    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size()) {
        return fail("invalid value `{}` for `--{}`", text, option);
    }
    return value;
}

/// `--features a,b -F c` -> {a, b, c}.
FeatureSelection feature_selection(const Matches& m) {
    FeatureSelection selection;
    for (const auto& value : m.values("features")) {
        for (auto part : value | std::views::split(',')) {
            std::string feature{part.begin(), part.end()};
            std::erase(feature, ' ');
            if (!feature.empty()) {
                selection.features.push_back(std::move(feature));
            }
        }
    }
    selection.no_default_features = m.flag("no-default-features");
    selection.all_features = m.flag("all-features");
    return selection;
}

ResolveOptions resolve_options(const Matches& m) {
    ResolveOptions options;
    options.locked = m.flag("locked");
    options.platform = m.value("target"); // platform-specific dependencies follow `--target`
    options.features = feature_selection(m);
    return options;
}

/// What a command works on: a package, or a workspace with all or one (`-p`) member.
struct Context {
    Project project;
    Manifest root; // what resolve() and build() get: the package, or the workspace's synthetic root
    std::optional<std::string> member;

    [[nodiscard]] bool is_workspace() const { return project.workspace.has_value(); }
    /// Packages to look for targets in: the member (or package), or every member.
    [[nodiscard]] std::vector<const Manifest*> packages() const {
        std::vector<const Manifest*> out;
        if (!is_workspace()) {
            out.push_back(&*project.package);
            return out;
        }
        for (const auto& m : project.workspace->members) {
            if (!member || m.name == *member) {
                out.push_back(&m);
            }
        }
        return out;
    }
    /// Feature options went into the workspace root's dependencies on its members.
    void adjust(ResolveOptions& options) const {
        if (is_workspace()) {
            options.features = {};
        }
    }
};

/// Commands run at a workspace's root work on every member; in a member's directory,
/// on that member. `-p <NAME>` picks a member and `--workspace` all of them.
Result<Context> load_context(const Matches& m) {
    return load_project().and_then([&](Project project) -> Result<Context> {
        const auto chosen = m.value("package");
        if (!project.workspace) {
            if (chosen && *chosen != project.package->name) {
                return fail("`-p {}`: this is the package `{}`, not a workspace", *chosen, project.package->name);
            }
            Manifest root = *project.package;
            return Context{.project = std::move(project), .root = std::move(root), .member = std::nullopt};
        }
        const auto& ws = *project.workspace;
        std::optional<std::string> member;
        if (chosen) {
            if (m.flag("workspace")) {
                return fail("use either `-p <NAME>` or `--workspace`, not both");
            }
            if (ws.find(*chosen) == nullptr) {
                std::string names;
                for (const auto& mem : ws.members) {
                    names += (names.empty() ? "" : ", ") + mem.name;
                }
                return fail("`{}` is not a member of the workspace (members: {})", *chosen, names);
            }
            member = *chosen;
        } else if (!m.flag("workspace") && !project.at_workspace_root) {
            member = project.package->name;
        }
        MemberSelection selection{.member = member, .features = feature_selection(m)};
        if (!member && (!selection.features.features.empty() || selection.features.no_default_features)) {
            return fail("`--features` and `--no-default-features` apply to one package; choose the member with "
                        "`-p <NAME>`");
        }
        Manifest root = workspace_root_manifest(ws, selection);
        return Context{.project = std::move(project), .root = std::move(root), .member = std::move(member)};
    });
}

Result<BuildOptions> build_options(const Matches& m) {
    BuildOptions options;
    if (const auto profile = m.value("profile")) {
        if (m.flag("release") && *profile != "release") {
            return fail("`--release` is the same as `--profile release`; it cannot be combined with `--profile {}`",
                        *profile);
        }
        options.profile = *profile;
    } else if (m.flag("release")) {
        options.profile = "release";
    }
    options.resolve = resolve_options(m);
    options.platform = m.value("target");
    options.deny_warnings = m.flag("deny-warnings") || lints::deny_from_env();
    const auto jobs = m.value("jobs");
    if (!jobs) {
        options.jobs = config::current().jobs(); // `build.jobs` in the configuration files
        return options;
    }
    return parse_number<unsigned>(*jobs, "jobs").and_then([&](unsigned n) -> Result<BuildOptions> {
        if (n == 0) {
            return fail("`--jobs` must be at least 1");
        }
        options.jobs = n;
        return options;
    });
}

// --- new / init -----------------------------------------------------------

/// `cx new --modules`: says so when the C++ compiler a build would use here can't `import std`.
void warn_without_import_std() {
    const auto& configured = config::current().toolchain;
    if (configured.compiler && *configured.compiler != "system") {
        return; // a managed compiler: checked when building
    }
    std::optional<path> cxx;
    if (const char* env = std::getenv("CXX"); env != nullptr && *env != '\0') {
        cxx = process::find_program(env);
    } else if (configured.cxx) {
        cxx = process::find_program(*configured.cxx);
    } else {
        cxx = default_cxx_compiler();
    }
    if (!cxx) {
        term::warn("no C++ compiler was found to build it with; `import std` needs Clang 18 or newer with libc++, "
                   "Clang 19 or newer or GCC 15 or newer, or MSVC 19.35 or newer (e.g. `[toolchain] compiler = "
                   "\"clang@22\"`)");
        return;
    }
    auto checked = std_module::probe(*cxx).and_then(std_module::check_supported);
    if (!checked) {
        term::warn(checked.error().message());
    }
}

Result<ScaffoldOptions> scaffold_settings(const Matches& m, const path& dir) {
    if (m.flag("lib") && m.flag("bin")) {
        return fail("`--lib` and `--bin` cannot be used together");
    }
    return fs::absolute(dir).and_then([&](const path& absolute) -> Result<ScaffoldOptions> {
        ScaffoldOptions options;
        options.library = m.flag("lib");
        options.language = m.flag("c") ? Language::C : Language::Cxx;
        options.modules = m.flag("modules");
        const auto normal = absolute.lexically_normal();
        const auto dir_name = normal.has_filename() ? normal.filename() : normal.parent_path().filename();
        options.name = m.value("name").value_or(dir_name.string());

        if (const auto vcs = m.value("vcs")) {
            if (*vcs != "git" && *vcs != "none") {
                return fail("unknown `--vcs` value `{}` (expected `git` or `none`)", *vcs);
            }
            options.init_git = *vcs == "git";
        }
        // As `uv init --author-from`: "auto" takes git's author when there is one.
        const auto author_from = m.value("author-from").value_or("auto");
        if (author_from != "auto" && author_from != "git" && author_from != "none") {
            return fail("unknown `--author-from` value `{}` (expected `auto`, `git` or `none`)", author_from);
        }
        if (author_from != "none") {
            auto author = git::author();
            if (author) {
                options.author = std::move(*author);
            } else if (author_from == "git") {
                return fail("`--author-from git`: {}; or use `--author-from none`", author.error().message());
            }
        }
        const auto std_value = m.value("std");
        if (!std_value) {
            return options;
        }
        std::string text = *std_value;
        for (std::string_view prefix : {"c++", "c"}) {
            if (text.starts_with(prefix)) {
                text.erase(0, prefix.size());
                break;
            }
        }
        return parse_number<int>(text, "std").transform([&](int standard) {
            options.standard = standard;
            return std::move(options);
        });
    });
}

Result<int> run_scaffold(const Matches& m, const path& dir, bool is_new) {
    if (is_new && fs::exists(dir)) {
        return fail("destination `{}` already exists; use `cx init` to create a package in an existing directory",
                    dir.string());
    }
    return scaffold_settings(m, dir).and_then([&](const ScaffoldOptions& options) {
        return scaffold(dir, options)
            // Validate what we wrote (e.g. an unsupported --std) and remove the manifest if it is invalid.
            .and_then([&] {
                return load_manifest(dir).or_else([&](Error error) -> Result<Manifest> {
                    (void)fs::remove_file(dir / kManifestName);
                    return std::unexpected(std::move(error));
                });
            })
            .transform([&](const Manifest& manifest) {
                term::status("Created", "{} `{}` package{}", options.library ? "library" : "binary (application)",
                             options.name, is_new ? "" : " in " + manifest.root.string());
                if (options.modules) {
                    warn_without_import_std();
                }
                return 0;
            });
    });
}

/// `cx new --template`: where the template is, named ones first.
Result<path> template_dir(const Matches& m) {
    std::string text = *m.value("template");
    if (is_valid_name(text) && !fs::exists(text)) {
        if (auto named = config::current().template_source(text)) {
            text = named->first;
        } else if (auto builtin = templates::builtin(text); !builtin || *builtin) {
            // cx's own templates come after the configuration's, which may replace them.
            return builtin.transform([](const std::optional<path>& dir) { return *dir; });
        } else if (text.find('/') == std::string::npos) {
            std::string names;
            for (const auto name : templates::builtin_names()) {
                names += std::format("{}`{}`", names.empty() ? "" : ", ", name);
            }
            return fail("unknown template `{}`: it's neither a directory, a name in `[templates]` (add one with "
                        "`cx config set templates.{} <directory or git URL>`) nor one of cx's ({})",
                        text, text, names);
        }
    }
    return templates::parse_source(text, m.value("tag"), m.value("branch"), m.value("rev")).and_then(templates::fetch);
}

/// Asks for a placeholder on the terminal: "Port to listen on [8080]: ".
std::optional<std::string> ask_placeholder(const templates::Placeholder& placeholder) {
    std::print(stderr, "{}{}: ", placeholder.prompt.value_or(placeholder.name),
               placeholder.default_value ? std::format(" [{}]", *placeholder.default_value) : std::string{});
    std::fflush(stderr);
    std::string line;
    if (!std::getline(std::cin, line)) {
        return std::nullopt;
    }
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    return line;
}

Result<int> new_from_template(const Matches& m, const path& dir) {
    for (std::string_view flag : {"lib", "bin", "c"}) {
        if (m.flag(flag)) {
            return fail("`--{}` doesn't apply with `--template`: the template decides the package's files", flag);
        }
    }
    if (m.value("std")) {
        return fail("`--std` doesn't apply with `--template`: the template's cx.toml sets the standard");
    }
    std::map<std::string, std::string, std::less<>> defines;
    for (const auto& define : m.values("define")) {
        const auto eq = define.find('=');
        if (eq == std::string::npos || eq == 0) {
            return fail("`--define {}`: expected KEY=VALUE", define);
        }
        defines.insert_or_assign(define.substr(0, eq), define.substr(eq + 1));
    }
    return scaffold_settings(m, dir).and_then([&](const ScaffoldOptions& options) -> Result<int> {
        if (!is_valid_package_name(options.name)) {
            return fail("invalid package name `{}`: {}", options.name, package_name_rule(options.name));
        }
        auto tmpl = template_dir(m).and_then(templates::load);
        if (!tmpl) {
            return forward_error(tmpl);
        }
        const auto now =
            std::chrono::year_month_day{std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now())};
        const std::map<std::string, std::string, std::less<>> builtins{
            {"name", options.name},
            {"id", to_identifier(options.name)},
            {"authors", options.author ? std::format("[{}]", author_toml(*options.author)) : std::string{"[]"}},
            {"year", std::format("{}", static_cast<int>(now.year()))}};
        std::optional<templates::Ask> ask;
        if (term::stdin_is_terminal()) {
            ask = ask_placeholder;
        }
        auto files = templates::values(*tmpl, builtins, defines, ask).and_then([&](const auto& values) {
            return templates::render(*tmpl, values);
        });
        if (!files) {
            return forward_error(files);
        }
        // A template that doesn't make a valid package leaves nothing behind (the directory is new).
        return scaffold_files(dir, *files, options.init_git)
            .and_then([&] { return load_manifest(dir); })
            .transform([&](const Manifest& manifest) {
                term::status("Created", "`{}` package from the template{}", manifest.name,
                             tmpl->description.empty() ? std::string{} : " `" + tmpl->description + "`");
                return 0;
            })
            .or_else([&](Error error) -> Result<int> {
                (void)fs::remove_all(dir);
                return std::unexpected(std::move(error));
            });
    });
}

Result<int> cmd_new(const Matches& m) {
    const path dir = *m.positional(0);
    if (!m.value("template")) {
        for (std::string_view option : {"define", "tag", "branch", "rev"}) {
            if (!m.values(option).empty()) {
                return fail("`--{}` only applies with `--template`", option);
            }
        }
        return run_scaffold(m, dir, true);
    }
    if (fs::exists(dir)) {
        return fail("destination `{}` already exists; templates only create new directories", dir.string());
    }
    return new_from_template(m, dir);
}

/// `cx init --from CMakeLists.txt --from vcpkg.json`: a cx.toml drafted from the build the
/// project already has, with what couldn't be translated listed.
Result<int> run_import(const Matches& m, const path& dir) {
    for (std::string_view flag : {"lib", "bin", "c"}) {
        if (m.flag(flag)) {
            return fail("`--{}` can't be combined with `--from`: the imported build says what the package is", flag);
        }
    }
    return scaffold_settings(m, dir).and_then([&](const ScaffoldOptions& options) -> Result<int> {
        auto root = fs::absolute(dir);
        if (!root) {
            return forward_error(root);
        }
        const auto package_dir = root->lexically_normal();
        if (fs::exists(package_dir / kManifestName)) {
            return fail("`{}` already exists in `{}`", kManifestName, package_dir.string());
        }
        std::vector<importer::Draft> drafts;
        bool read_vcpkg = false;
        bool read_cmake = false;
        for (const auto& from : m.values("from")) {
            auto file = fs::absolute(from);
            if (!file) {
                return forward_error(file);
            }
            const auto name = file->filename().string();
            Result<importer::Draft> draft = fail("`--from` takes a `CMakeLists.txt` or a `vcpkg.json`, not `{}`", from);
            if (name == "CMakeLists.txt") {
                read_cmake = true;
                draft = importer::from_cmake(*file, package_dir);
            } else if (name == "vcpkg.json") {
                read_vcpkg = true;
                draft = fs::read_file(*file).and_then([&](const std::string& text) {
                    return importer::from_vcpkg(text, file->lexically_relative(package_dir).generic_string());
                });
            }
            if (!draft) {
                return forward_error(draft);
            }
            drafts.push_back(std::move(*draft));
        }
        auto draft = importer::merge(std::move(drafts));
        if (read_cmake && !read_vcpkg && fs::is_regular_file(package_dir / "vcpkg.json")) {
            draft.notes.push_back("there is a vcpkg.json too: add `--from vcpkg.json` to take dependencies from vcpkg");
        }
        // --name and --std win over what the files say.
        if (const auto name = m.value("name")) {
            draft.name = *name;
        }
        if (options.standard) {
            draft.standard = options.standard;
        }
        const auto text = importer::to_toml(draft, options.name, options.author);
        // What cx would read back: an invalid draft is cx's bug, never the user's file.
        auto manifest = parse_manifest(text, package_dir);
        if (!manifest) {
            return fail("`cx init --from` drafted an invalid cx.toml ({}); please report this", manifest.error().message());
        }
        for (const auto& note : draft.notes) {
            term::warn(note);
        }
        if (m.flag("dry-run")) {
            std::print("{}", text);
            return 0;
        }
        return scaffold_manifest(package_dir, text, options.init_git)
            .and_then([&] { return load_manifest(package_dir); })
            .and_then([&](const Manifest& written) {
                // [[bin]] paths and the like must point at real files.
                return scan_layout(written).transform([&](const PackageLayout&) { return written; });
            })
            .or_else([&](Error error) -> Result<Manifest> {
                (void)fs::remove_file(package_dir / kManifestName);
                return std::unexpected(std::move(error));
            })
            .transform([&](const Manifest& written) {
                std::string sources;
                for (const auto& source : draft.sources) {
                    sources += (sources.empty() ? "`" : ", `") + source + "`";
                }
                term::status("Created", "`{}` package from {}{}", written.name, sources,
                             draft.notes.empty() ? std::string{}
                                                 : std::format("; {} note{} above, also at the end of cx.toml",
                                                               draft.notes.size(), draft.notes.size() == 1 ? "" : "s"));
                return 0;
            });
    });
}

/// `cx init --cmake-preset`: a CMake project gets the dependencies in its cx.toml
/// from cx. Writes a cx.toml with `build = "cmake"` if there is none, `cx-provider.cmake`, and a
/// `cx` configure preset; never replaces a file or a preset.
Result<int> run_cmake_preset(const Matches& m, const path& dir) {
    if (!fs::is_regular_file(dir / "CMakeLists.txt")) {
        return fail("`--cmake-preset` is for a CMake project, and `{}` has no CMakeLists.txt; for a new cx package, "
                    "leave it out",
                    dir.string());
    }
    if (!fs::exists(dir / kManifestName)) {
        auto absolute = fs::weakly_canonical(dir);
        if (!absolute) {
            return forward_error(absolute);
        }
        const auto name = m.value("name").value_or(absolute->filename().string());
        if (!is_valid_package_name(name)) {
            return fail("`{}` is not a valid package name; choose one with `--name <NAME>`", name);
        }
        const auto manifest = std::format("[package]\nname = {}\nversion = \"0.1.0\"\n"
                                          "# CMakeLists.txt builds this package; cx provides the dependencies below.\n"
                                          "build = \"cmake\"\n\n[dependencies]\n",
                                          toml::quote(name));
        if (auto written = scaffold_manifest(dir, manifest, false); !written) {
            return forward_error(written);
        }
        term::status("Created", "`{}` with `build = \"cmake\"`", (dir / kManifestName).string());
    }
    const auto bootstrap = dir / std::string{cmake_provider::kBootstrapName};
    if (!fs::exists(bootstrap)) {
        if (auto written = fs::write_file(bootstrap, cmake_provider::bootstrap_script()); !written) {
            return forward_error(written);
        }
        term::status("Created", "`{}`", bootstrap.string());
    }
    const auto presets_file = dir / "CMakePresets.json";
    std::optional<std::string> existing;
    if (fs::exists(presets_file)) {
        auto text = fs::read_file(presets_file);
        if (!text) {
            return forward_error(text);
        }
        existing = std::move(*text);
    }
    auto presets = cmake_provider::presets_with_cx(existing);
    if (!presets) {
        return forward_error(presets);
    }
    if (!*presets) {
        term::note(std::format("`{}` already has a `cx` preset; left it as it is", presets_file.string()));
    } else if (auto written = fs::write_file(presets_file, **presets); !written) {
        return forward_error(written);
    } else {
        term::status(existing ? "Updated" : "Created", "`{}` with the `cx` configure preset", presets_file.string());
    }
    term::note("configure with `cmake --preset cx`; find_package() of the dependencies in cx.toml is answered by cx");
    return 0;
}

Result<int> cmd_init(const Matches& m) {
    const path dir = m.positional(0).value_or(".");
    if (m.flag("cmake-preset")) {
        if (!m.values("from").empty()) {
            return fail("use either `--from` or `--cmake-preset`, not both");
        }
        return run_cmake_preset(m, dir);
    }
    if (!m.values("from").empty()) {
        return run_import(m, dir);
    }
    if (m.flag("dry-run")) {
        return fail("`--dry-run` only applies with `--from`");
    }
    return run_scaffold(m, dir, false);
}

// --- build / run / test ---------------------------------------------------

Result<BuildOptions> context_build_options(const Matches& m, const Context& ctx) {
    return build_options(m).transform([&](BuildOptions options) {
        ctx.adjust(options.resolve);
        options.package = ctx.member;
        return options;
    });
}

Result<void> add_named_examples(const Matches& m, const Context& ctx, BuildOptions& options);

Result<std::size_t> positive_number(const Matches& m, std::string_view option, std::size_t fallback);

// --- unused dependencies and feature combinations ---------------

/// `--unused-deps`: warns about the built packages' dependencies none of their files include.
Result<void> warn_unused_dependencies(const BuildResult& result) {
    std::map<std::string, visibility::DependencyHeaders> headers;
    for (const auto& pkg : result.resolution.packages) {
        headers.emplace(pkg.name, visibility::headers_of(pkg));
    }
    std::size_t found = 0;
    for (const auto& p : result.packages) {
        const auto generated = result.resolution.root.target_dir() / "cx" / "gen" / package_file_name(p.manifest.name);
        auto includes = hygiene::package_includes(p.manifest, {generated});
        if (!includes) {
            return forward_error(includes);
        }
        for (const auto& unused : hygiene::unused_dependencies(p.manifest, *includes, headers)) {
            term::warn(hygiene::unused_message(p.manifest.name, unused));
            ++found;
        }
    }
    if (found == 0) {
        term::status("Checked", "every dependency is used");
    }
    return {};
}

/// Runs a command's build step once, or with `--each-feature`/`--feature-powerset` once per
/// feature set of each selected package, each in its own `target/cx-features/` directory.
/// Every set runs even after one fails; the error lists the failing ones as flags.
Result<int> for_feature_sets(const Matches& m, const Context& ctx, std::string_view command,
                             const std::function<Result<int>(const Manifest&, BuildOptions)>& run) {
    auto base = context_build_options(m, ctx);
    if (!base) {
        return forward_error(base);
    }
    const bool each = m.flag("each-feature");
    const bool powerset = m.flag("feature-powerset");
    if (each && powerset) {
        return fail("use either `--each-feature` or `--feature-powerset`, not both");
    }
    if (m.value("depth") && !powerset) {
        return fail("`--depth` only applies with `--feature-powerset`");
    }
    if (!each && !powerset) {
        return run(ctx.root, *base);
    }
    if (!m.values("features").empty() || m.flag("no-default-features") || m.flag("all-features")) {
        return fail("`--{}` chooses the features itself; leave out `--features`, `--no-default-features` and "
                    "`--all-features`",
                    each ? "each-feature" : "feature-powerset");
    }
    std::optional<std::size_t> depth;
    if (m.value("depth")) {
        auto n = positive_number(m, "depth", 1);
        if (!n) {
            return forward_error(n);
        }
        depth = *n;
    }
    const auto combinations = each ? hygiene::Combinations::EachFeature : hygiene::Combinations::Powerset;
    std::vector<std::string> failed;
    std::size_t total = 0;
    for (const auto* package : ctx.packages()) {
        const auto sets = hygiene::feature_sets(*package, combinations, depth);
        if (sets.size() > 64) {
            term::warn(std::format("`{}` has {} feature sets to build; limit them with `--depth <N>`", package->name,
                                   sets.size()));
        }
        for (const auto& set : sets) {
            ++total;
            const auto shown = (ctx.is_workspace() ? "-p " + package->name + " " : std::string{}) + hygiene::flags(set);
            BuildOptions options = *base;
            Manifest root = ctx.root;
            if (ctx.is_workspace()) {
                root = workspace_root_manifest(*ctx.project.workspace,
                                               {.member = package->name, .features = hygiene::selection(set)});
                options.package = package->name;
            } else {
                options.resolve.features = hygiene::selection(set);
            }
            // Features change the generated CMake, so each set has its own build tree.
            const auto key = std::format("{} {} {}", package->name, shown, options.platform.value_or(""));
            options.output_dir = ctx.root.target_dir() / "cx-features" /
                                 std::format("{}-{}", options.profile, fs::hex(fs::fnv1a(key)));
            term::status("Features", "{}", shown);
            auto outcome = run(root, std::move(options));
            if (!outcome) {
                term::warn(std::format("with `{}`: {}", shown, outcome.error().message()));
            }
            if (!outcome || *outcome != 0) {
                failed.push_back(shown);
            }
        }
    }
    if (!failed.empty()) {
        std::string list;
        for (const auto& flags : failed) {
            list += std::format("\n    cx {} {}", command, flags);
        }
        return fail("{} of {} feature set{} failed; to reproduce:{}", failed.size(), total, total == 1 ? "" : "s",
                    list);
    }
    term::status("Finished", "{} feature set{}", total, total == 1 ? "" : "s");
    return 0;
}

Result<int> cmd_build(const Matches& m) {
    return load_context(m).and_then([&](const Context& ctx) {
        bool unused_checked = false;
        return for_feature_sets(m, ctx, "build", [&](const Manifest& root, BuildOptions options) -> Result<int> {
            const bool all = m.flag("all-targets");
            options.build_tests = all || m.flag("tests");
            options.build_examples = all || m.flag("examples");
            options.build_benches = all || m.flag("benches");
            if (auto added = add_named_examples(m, ctx, options); !added) {
                return forward_error(added);
            }
            // `--timings[=html|json|trace]`.
            if (m.flag("timings")) {
                auto timings = timings::parse_options(m.value("timings").value_or(""));
                if (!timings) {
                    return forward_error(timings);
                }
                options.timings = *timings;
            }
            return build(root, options).and_then([&](const BuildResult& result) -> Result<int> {
                if (m.flag("unused-deps") && !std::exchange(unused_checked, true)) {
                    if (auto warned = warn_unused_dependencies(result); !warned) {
                        return forward_error(warned);
                    }
                }
                return 0;
            });
        });
    });
}

/// Runs a built executable with `args`, showing its path relative to the current directory.
/// `runner` (from `[target.<triple>]`, e.g. qemu) goes in front of the program.
/// Runs a built program. `env` (such as `cmake -E env VAR=...`) goes before the runner and
/// isn't shown.
Result<int> run_executable(const path& program, const std::vector<std::string>& args,
                           const std::vector<std::string>& runner = {}, const std::vector<std::string>& env = {}) {
    auto argv = firmware::run_command(runner, program.string(), args);
    auto shown = argv;
    if (auto cwd = fs::current_path()) {
        if (auto rel = fs::relative(program, *cwd)) {
            shown[runner.size()] = rel->string();
        }
    }
    term::status("Running", "`{}`", process::to_display(shown));
    std::fflush(stderr);
    argv.insert(argv.begin(), env.begin(), env.end());
    return process::run(argv).transform([](const process::Output& out) { return out.exit_code; });
}

// --- coverage --------------------------------------------------

/// `--coverage`: the `coverage` profile, unless `--profile` names one built on it.
Result<void> use_coverage_profile(const Matches& m, const Manifest& root, BuildOptions& options) {
    if (!m.flag("coverage")) {
        if (m.value("report") || m.flag("include-deps")) {
            return fail("`--report` and `--include-deps` only apply with `--coverage`");
        }
        return {};
    }
    if (m.flag("release")) {
        return fail("`--coverage` builds with the `coverage` profile; it cannot be combined with `--release`");
    }
    if (!m.value("profile")) {
        options.profile = "coverage";
    }
    if (const auto report = m.value("report");
        report && *report != "summary" && *report != "html" && *report != "lcov" && *report != "cobertura") {
        return fail("unknown `--report {}` (expected `summary`, `html`, `lcov` or `cobertura`)", *report);
    }
    options.coverage_dependencies = m.flag("include-deps");
    return resolve_profile(root, options.profile).and_then([&](const Profile& profile) -> Result<void> {
        if (!profile.coverage) {
            return fail("`--coverage` needs a profile built on `coverage`, and `{0}` isn't one; add "
                        "`inherits = \"coverage\"` to `[profile.{0}]`, or leave out `--profile`",
                        profile.name);
        }
        return {};
    });
}

/// The `cmake -E env LLVM_PROFILE_FILE=...` prefix that makes Clang's programs write their
/// profiles where cx reads them (nothing for GCC, whose files go next to the objects).
Result<std::vector<std::string>> coverage_env(const coverage::BuildInfo& info, const path& profiles_dir) {
    if (info.backend != coverage::Backend::Llvm) {
        return std::vector<std::string>{};
    }
    return provision::require(provision::Tool::CMake).transform([&](const provision::Located& cmake) {
        return std::vector<std::string>{cmake.program.string(), "-E", "env",
                                        "LLVM_PROFILE_FILE=" + coverage::profile_pattern(profiles_dir)};
    });
}

/// The instrumented programs and shared libraries of the built packages, for `llvm-cov`.
std::vector<path> coverage_objects(const BuildResult& result) {
    const bool qualify = result.resolution.root.workspace_members.size() > 1;
    std::vector<path> out;
    for (const auto& p : result.packages) {
        for (const auto& t : p.layout.targets) {
            if (!features_enabled(t, p.features)) {
                continue;
            }
            if (t.kind == Target::Kind::Bin) {
                out.push_back(executable_path(result.output_dir, t));
            } else if (t.kind == Target::Kind::Test) {
                out.push_back(test_program_path(result.build_dir, result.profile, p.manifest.name, t, qualify));
            }
        }
        if (p.manifest.library_kind != LibraryKind::Static && p.layout.compiles_library()) {
            for (const auto& file :
                 {"lib" + p.manifest.name + ".so", "lib" + p.manifest.name + ".dylib", p.manifest.name + ".dll"}) {
                out.push_back(result.output_dir / file);
            }
        }
    }
    std::erase_if(out, [](const path& p) { return !fs::is_regular_file(p); });
    return out;
}

/// Reads what the programs wrote, then prints the summary and writes the `--report`.
Result<void> report_coverage(const Matches& m, const BuildResult& result, const coverage::BuildInfo& info) {
    const auto profiles = result.output_dir / "profiles";
    const auto under = [](const path& file, const path& dir) {
        const auto relative = file.lexically_relative(dir);
        return !relative.empty() && *relative.begin() != "..";
    };
    const bool include_deps = m.flag("include-deps");
    // Only the package's own code, unless --include-deps: tests, examples and generated files never.
    const auto keep = [&](const path& file) {
        for (const auto& p : result.packages) {
            if (under(file, p.manifest.root / "src") || under(file, p.manifest.root / "include")) {
                return true;
            }
        }
        if (include_deps) {
            for (const auto& pkg : result.resolution.packages) {
                if (!pkg.source_dir.empty() && under(file, pkg.source_dir)) {
                    return true;
                }
            }
        }
        return false;
    };
    return coverage::collect(info, result.build_dir, profiles, coverage_objects(result))
        .transform([&](const coverage::Report& all) { return coverage::filter(all, keep); })
        .and_then([&](const coverage::Report& report) -> Result<void> {
            const auto& root = result.resolution.root.root;
            if (report.files.empty()) {
                term::warn("the coverage data has no lines of the package's own sources (`src/`, `include/`)");
            }
            const auto lines = coverage::summary(report, root);
            term::status("Coverage", "{}", lines.front());
            if (!term::quiet()) {
                for (std::size_t i = 1; i < lines.size(); ++i) {
                    std::println(stderr, "{:13}{}", "", lines[i]);
                }
            }
            if (messages::json_mode()) {
                const auto totals = coverage::totals(report);
                auto msg = messages::message("coverage");
                for (const auto& [name, counts] :
                     {std::pair{"lines", totals.lines}, std::pair{"functions", totals.functions},
                      std::pair{"branches", totals.branches}}) {
                    msg.set(name, json::Object{{"covered", counts.covered}, {"total", counts.total}});
                }
                messages::emit(msg);
            }
            const auto kind = m.value("report").value_or("summary");
            if (kind == "summary") {
                return {};
            }
            const auto default_output = kind == "html"   ? result.output_dir / "report"
                                        : kind == "lcov" ? result.output_dir / "lcov.info"
                                                         : result.output_dir / "cobertura.xml";
            const path output = m.value("output") ? path{*m.value("output")} : default_output;
            Result<void> written;
            if (kind == "html") {
                written = coverage::write_html(report, root, output);
            } else if (kind == "lcov") {
                written = fs::write_file(output, coverage::to_lcov(report));
            } else {
                written = fs::write_file(output, coverage::to_cobertura(report, root, kVersion));
            }
            return written.transform(
                [&] { term::status("Wrote", "{}", (kind == "html" ? output / "index.html" : output).string()); });
        });
}

std::string names_of(const std::vector<const Target*>& targets) {
    std::string out;
    for (const auto* t : targets) {
        out += (out.empty() ? "" : ", ") + t->name;
    }
    return out;
}

/// A target and the package it belongs to.
struct Located {
    std::string package;
    Target target;
};

/// Finds a target by kind and name in the packages, failing with what exists.
Result<Located> find_target(const std::vector<std::pair<const Manifest*, PackageLayout>>& layouts, Target::Kind kind,
                            const std::string& name) {
    std::vector<Located> found;
    std::vector<const Target*> all;
    for (const auto& [manifest, layout] : layouts) {
        for (const auto* t : layout.of(kind)) {
            all.push_back(t);
            if (t->name == name) {
                found.push_back({manifest->name, *t});
            }
        }
    }
    if (found.size() == 1) {
        return found.front();
    }
    if (found.size() > 1) {
        return fail("several members have a {} called `{}`; choose one with `-p <NAME>`", to_string(kind), name);
    }
    const auto dir = kind == Target::Kind::Example ? "examples" : "src/bin";
    return fail("no {} named `{}`{}", to_string(kind), name,
                all.empty() ? std::format("; add `{}/{}.cpp`", dir, name)
                            : std::format(" (available: {})", names_of(all)));
}

using Layouts = std::vector<std::pair<const Manifest*, PackageLayout>>;

/// The layouts of the packages a command works on (the package, or the selected members).
Result<Layouts> scan_layouts(const Context& ctx) {
    Layouts layouts;
    for (const auto* manifest : ctx.packages()) {
        auto layout = scan_layout(*manifest);
        if (!layout) {
            return forward_error(layout);
        }
        layouts.emplace_back(manifest, std::move(*layout));
    }
    return layouts;
}

/// `--example` or `--bin` without a name: as in Cargo, an error that lists the choices.
std::unexpected<Error> list_targets(const Layouts& layouts, Target::Kind kind) {
    std::vector<const Target*> all;
    for (const auto& [manifest, layout] : layouts) {
        std::ranges::copy(layout.of(kind), std::back_inserter(all));
    }
    const bool example = kind == Target::Kind::Example;
    const auto option = example ? "--example" : "--bin";
    if (all.empty()) {
        return fail("`{}` takes the name of {}, but there are none; add one as `{}/<NAME>.cpp`", option,
                    example ? "an example" : "a binary", example ? "examples" : "src/bin");
    }
    return fail("`{}` takes the name of {}; available {}: {}", option, example ? "an example" : "a binary",
                example ? "examples" : "binaries", names_of(all));
}

/// The binary or example `cx run` should run.
Result<Located> run_target(const Matches& m, const Context& ctx) {
    auto scanned = scan_layouts(ctx);
    if (!scanned) {
        return forward_error(scanned);
    }
    const auto& layouts = *scanned;
    const auto bin = m.value("bin");
    const auto example = m.value("example");
    if (bin && example) {
        return fail("use either `--bin` or `--example`, not both");
    }
    if (example) {
        return example->empty() ? list_targets(layouts, Target::Kind::Example)
                                : find_target(layouts, Target::Kind::Example, *example);
    }
    if (bin) {
        return bin->empty() ? list_targets(layouts, Target::Kind::Bin)
                            : find_target(layouts, Target::Kind::Bin, *bin);
    }
    std::vector<Located> bins;
    std::vector<const Target*> all;
    for (const auto& [manifest, layout] : layouts) {
        if (manifest->default_run) {
            return find_target({{manifest, layout}}, Target::Kind::Bin, *manifest->default_run);
        }
        for (const auto* t : layout.of(Target::Kind::Bin)) {
            bins.push_back({manifest->name, *t});
            all.push_back(t);
        }
    }
    if (bins.empty()) {
        if (ctx.is_workspace() && !ctx.member) {
            return fail("no member of the workspace has a binary to run");
        }
        const auto& only = *ctx.packages().front();
        return fail("package `{}` has no binary to run: add `src/main.{}`", only.name,
                    only.language == Language::C ? "c" : "cpp");
    }
    if (bins.size() > 1) {
        return fail("`cx run` could not determine which binary to run; use `--bin <NAME>` (available: {}), or set "
                    "`default-run = \"<NAME>\"` in [package]",
                    names_of(all));
    }
    return bins.front();
}

/// Fails if a target's required features are not enabled in this build.
Result<void> check_features(const Target& t, const std::vector<std::string>& enabled) {
    if (features_enabled(t, enabled)) {
        return {};
    }
    std::string list;
    for (const auto& f : t.required_features) {
        list += (list.empty() ? "" : ",") + f;
    }
    return fail("{} `{}` requires the features `{}`; run with `--features {}`", to_string(t.kind), t.name, list, list);
}

const BuiltPackage* find_built(const BuildResult& result, std::string_view name) {
    auto it = std::ranges::find(result.packages, name,
                                [](const BuiltPackage& p) { return std::string_view{p.manifest.name}; });
    return it == result.packages.end() ? nullptr : &*it;
}

/// Builds `located` (an example) too, and no other example where that can be avoided.
void add_example(BuildOptions& options, const Located& located) {
    if (options.package) {
        options.build_examples = true; // member_targets() picks the member's examples
    } else if (features_enabled(located.target, {})) {
        options.targets.push_back(executable_target(located.package, located.target));
    } else {
        // Whether its features are on is only known after resolving.
        options.build_examples = true;
    }
}

/// `cx build --example <NAME>...`: those examples as well.
Result<void> add_named_examples(const Matches& m, const Context& ctx, BuildOptions& options) {
    const auto names = m.values("example");
    if (names.empty()) {
        return {};
    }
    auto layouts = scan_layouts(ctx);
    if (!layouts) {
        return forward_error(layouts);
    }
    for (const auto& name : names) {
        if (name.empty()) {
            return list_targets(*layouts, Target::Kind::Example);
        }
        auto located = find_target(*layouts, Target::Kind::Example, name);
        if (!located) {
            return forward_error(located);
        }
        add_example(options, *located);
    }
    return {};
}

/// `cx run hello.cpp`: builds the script in its cache directory and runs it.
Result<int> run_script(const Matches& m, const path& file) {
    if (m.value("bin") || m.value("example") || m.flag("coverage")) {
        return fail("`--bin`, `--example` and `--coverage` don't apply to a script");
    }
    return script::prepare(file).and_then([&](const script::Prepared& prepared) {
        cache::touch(prepared.manifest.root);
        return build_options(m)
            .and_then([&](BuildOptions options) { return build(prepared.manifest, options); })
            .and_then([&](const BuildResult& result) {
                const Target main{.kind = Target::Kind::Bin, .name = prepared.manifest.name, .is_main = true};
                return run_executable(executable_path(result.output_dir, main), m.trailing(), result.toolchain.runner);
            });
    });
}

Result<int> cmd_run(const Matches& m) {
    const auto first = m.positional(0);
    if (first && (m.flag("script") || script::is_script(*first))) {
        return run_script(m, *first);
    }
    if (m.flag("script")) {
        return fail("`--script` needs the file: `cx run --script <FILE> [-- <ARGS>...]`");
    }
    // Not a script: `cx run foo` passes `foo` to the program, as `cx run -- foo` does.
    std::vector<std::string> program_args;
    if (first) {
        program_args.push_back(*first);
    }
    program_args.insert(program_args.end(), m.trailing().begin(), m.trailing().end());
    return load_context(m).and_then([&](Context ctx) {
        return run_target(m, ctx).and_then([&](const Located& located) {
            return context_build_options(m, ctx)
                .and_then([&](BuildOptions options) {
                    // Build only the package the target belongs to.
                    if (ctx.is_workspace()) {
                        options.package = located.package;
                    }
                    if (located.target.kind == Target::Kind::Example) {
                        add_example(options, located);
                    }
                    return use_coverage_profile(m, ctx.root, options).and_then([&] {
                        return build(ctx.root, options);
                    });
                })
                .and_then([&](const BuildResult& result) -> Result<int> {
                    const auto* built = find_built(result, located.package);
                    const auto& features = built != nullptr ? built->features : result.resolution.root_features;
                    const auto program = executable_path(result.output_dir, located.target);
                    if (!m.flag("coverage")) {
                        return check_features(located.target, features).and_then([&] {
                            return run_executable(program, program_args, result.toolchain.runner);
                        });
                    }
                    // For programs whose tests are scripts.
                    return check_features(located.target, features)
                        .and_then([&] { return coverage::read_build_info(result.build_dir); })
                        .and_then([&](const coverage::BuildInfo& info) -> Result<int> {
                            const auto profiles = result.output_dir / "profiles";
                            auto env = coverage::clear(info, result.build_dir, profiles).and_then([&] {
                                return coverage_env(info, profiles);
                            });
                            if (!env) {
                                return forward_error(env);
                            }
                            auto code = run_executable(program, program_args, result.toolchain.runner, *env);
                            if (!code) {
                                return code;
                            }
                            return report_coverage(m, result, info).transform([&] { return *code; });
                        });
                });
        });
    });
}

Result<std::size_t> positive_number(const Matches& m, std::string_view option, std::size_t fallback) {
    const auto text = m.value(option);
    if (!text) {
        return fallback;
    }
    std::size_t n = 0;
    auto [ptr, ec] = std::from_chars(text->data(), text->data() + text->size(), n);
    if (ec != std::errc{} || ptr != text->data() + text->size() || n == 0) {
        return fail("`--{}` must be a positive number, not `{}`", option, *text);
    }
    return n;
}

/// The tests `cx test` runs: listed with `ctest -N`, then narrowed by FILTER, `--test`
/// and the member the command runs in.
Result<std::pair<std::vector<std::string>, std::vector<std::string>>>
select_tests(const Matches& m, const Context& ctx, const std::vector<std::string>& ctest_base,
             const std::vector<std::string>& programs) {
    auto list_argv = ctest_base;
    list_argv.emplace_back("--show-only");
    return process::run_checked(list_argv, {.capture_stdout = true})
        .transform_error(context("failed to list the tests with ctest"))
        .and_then(
            [&](const process::Output& out) -> Result<std::pair<std::vector<std::string>, std::vector<std::string>>> {
                auto all = test_runner::parse_list(out.stdout_text);
                test_runner::Selection selection{.filter = m.positional(0),
                                                 .exact = m.flag("exact"),
                                                 .tests = m.values("test"),
                                                 .member = std::nullopt};
                // In a workspace with several members, tests are called <member>/<stem>.
                if (ctx.member && ctx.root.workspace_members.size() > 1) {
                    selection.member = package_file_name(*ctx.member);
                }
                selection.programs = programs;
                return test_runner::select(all, selection).transform([&](std::vector<std::string> selected) {
                    return std::pair{std::move(all), std::move(selected)};
                });
            });
}

Result<int> cmd_test(const Matches& m) {
    std::optional<std::size_t> timeout;
    if (m.value("timeout")) {
        auto n = positive_number(m, "timeout", 1);
        if (!n) {
            return forward_error(n);
        }
        timeout = *n;
    }
    if (m.flag("exact") && !m.positional(0)) {
        return fail("`--exact` needs a FILTER: `cx test --exact <NAME>`");
    }
    return load_context(m).and_then([&](const Context& ctx) {
        bool unused_checked = false;
        return for_feature_sets(m, ctx, "test", [&](const Manifest& root, BuildOptions options) -> Result<int> {
            options.build_tests = true;
            if (auto checked = use_coverage_profile(m, root, options); !checked) {
                return forward_error(checked);
            }
            return build(root, options).and_then([&](const BuildResult& result) -> Result<int> {
                if (m.flag("unused-deps") && !std::exchange(unused_checked, true)) {
                    if (auto warned = warn_unused_dependencies(result); !warned) {
                        return forward_error(warned);
                    }
                }
                const bool has_tests = std::ranges::any_of(result.packages, [](const BuiltPackage& p) {
                    return !p.layout.of(Target::Kind::Test).empty();
                });
                if (!has_tests) {
                    term::warn("no tests found: add files to `tests/` (each file becomes a test executable)");
                    return 0;
                }
                // The ctest of the CMake that built (found once per run, so this is cheap).
                auto cmake = provision::require(provision::Tool::CMake);
                if (!cmake) {
                    return forward_error(cmake);
                }
                // `-C` matters for multi-config generators (Visual Studio, Xcode).
                const std::vector<std::string> base{provision::ctest(*cmake).string(), "--test-dir",
                                                    result.build_dir.string(), "-C",
                                                    std::string{result.profile.cmake_build_type()}};
                // The programs whose cases are the tests, by ctest name.
                std::vector<std::string> programs;
                for (const auto& p : result.packages) {
                    for (const auto* t : p.layout.of(Target::Kind::Test)) {
                        if (t->harness && *t->harness != "none") {
                            programs.push_back(ctx.root.workspace_members.size() > 1
                                                   ? package_file_name(p.manifest.name) + "/" + t->name
                                                   : t->name);
                        }
                    }
                }
                auto tests = select_tests(m, ctx, base, programs);
                if (!tests) {
                    return forward_error(tests);
                }
                const auto& [all, selected] = *tests;
                if (m.flag("list")) {
                    for (const auto& name : selected) {
                        if (messages::json_mode()) {
                            auto msg = messages::message("test-listed");
                            msg.set("name", name);
                            messages::emit(msg);
                        } else {
                            std::println("{}", name);
                        }
                    }
                    return 0;
                }
                if (selected.empty()) {
                    term::warn(
                        std::format("no tests found for `{}`: add files to its `tests/`", ctx.member.value_or("")));
                    return 0;
                }
                auto ctest = base;
                ctest.emplace_back("--output-on-failure");
                if (selected.size() != all.size()) {
                    ctest.insert(ctest.end(), {"--tests-regex", test_runner::names_regex(selected)});
                }
                if (!m.flag("no-fail-fast")) {
                    ctest.emplace_back("--stop-on-failure");
                }
                if (!timeout && ctx.root.test.timeout) {
                    timeout = static_cast<std::size_t>(*ctx.root.test.timeout);
                }
                if (timeout) {
                    ctest.insert(ctest.end(), {"--timeout", std::to_string(*timeout)});
                }
                if (const auto junit = m.value("junit")) {
                    // ctest would take a relative path as relative to the build tree.
                    auto file = fs::absolute(*junit);
                    if (!file) {
                        return forward_error(file);
                    }
                    if (auto made = fs::create_directories(file->parent_path()); !made) {
                        return forward_error(made);
                    }
                    ctest.insert(ctest.end(), {"--output-junit", file->string()});
                }
                if (options.jobs) {
                    ctest.insert(ctest.end(), {"--parallel", std::to_string(*options.jobs)});
                }
                ctest.insert(ctest.end(), m.trailing().begin(), m.trailing().end());
                // Start from no data, and tell Clang's programs where to write it.
                std::optional<coverage::BuildInfo> coverage_info;
                if (m.flag("coverage")) {
                    auto prepared = coverage::read_build_info(result.build_dir).and_then([&](coverage::BuildInfo info) {
                        const auto profiles = result.output_dir / "profiles";
                        return coverage::clear(info, result.build_dir, profiles)
                            .and_then([&] { return coverage_env(info, profiles); })
                            .transform([&](const std::vector<std::string>& env) {
                                ctest.insert(ctest.begin(), env.begin(), env.end());
                                return info;
                            });
                    });
                    if (!prepared) {
                        return forward_error(prepared);
                    }
                    coverage_info = *prepared;
                }
                if (result.packages.size() == 1) {
                    const auto& p = result.packages.front().manifest;
                    term::status("Testing", "{} v{}", p.name, p.version);
                } else {
                    term::status("Testing", "workspace with {} members", result.packages.size());
                }
                std::fflush(stderr);
                // With --message-format json, stdout only carries JSON, and ctest's output goes to stderr.
                const bool json = messages::json_mode();
                std::FILE* stream = json ? stderr : stdout;
                test_runner::Collector collector{selected};
                const auto report = [&](const std::vector<test_runner::Event>& events) {
                    if (json) {
                        for (const auto& event : events) {
                            messages::emit(test_runner::message(event));
                        }
                    }
                };
                auto run = process::run(ctest, {.on_output = [&](std::string_view chunk) {
                                            std::fwrite(chunk.data(), 1, chunk.size(), stream);
                                            std::fflush(stream);
                                            report(collector.feed(chunk));
                                        }});
                if (!run) {
                    return forward_error(run);
                }
                report(collector.finish());
                // Extra ctest arguments may run fewer tests than cx selected.
                const auto expected = m.trailing().empty() ? selected.size() : collector.finished().size();
                term::status("Finished", "{}", test_runner::summary(collector.finished(), expected));
                if (coverage_info) {
                    if (auto reported = report_coverage(m, result, *coverage_info); !reported) {
                        return forward_error(reported);
                    }
                }
                if (run->exit_code != 0) {
                    // Exit code 7, whatever ctest's own code was (ctest says 8 for failed tests).
                    std::vector<std::string> failed;
                    for (const auto& event : collector.finished()) {
                        if (event.outcome == test_runner::Outcome::Failed ||
                            event.outcome == test_runner::Outcome::Timeout) {
                            failed.push_back(event.name);
                        }
                    }
                    if (failed.empty()) {
                        return fail_kind(ErrorKind::Test, "ctest failed (exit code {})", run->exit_code);
                    }
                    return fail_kind(ErrorKind::Test, "{} test{} failed; run one again with `cx test --exact {}`",
                                     failed.size(), failed.size() == 1 ? "" : "s", failed.front());
                }
                return 0;
            });
        });
    });
}

// --- watch -----------------------------------------------------

Result<int> cmd_watch(const Matches& m) {
    // Everything after the command is the command's: `-x` there would be run as part of it.
    for (const auto& arg : m.trailing()) {
        if (arg == "--") {
            break;
        }
        if (arg == "-x" || arg.starts_with("--exec")) {
            return fail("`{}` after the command is taken as the command's own option; give either the command "
                        "(`cx watch {}`) or `-x` options (`cx watch -x 'cx {}' -x ...`), not both",
                        arg, m.trailing().front(), m.trailing().front());
        }
    }
    auto commands = watch::commands(m.trailing(), m.values("exec"));
    if (!commands) {
        return forward_error(commands);
    }
    if (std::ranges::any_of(*commands, [](const auto& c) { return c.front() == "watch"; })) {
        return fail("`cx watch` can't watch itself");
    }
    auto exe = process::current_executable();
    if (!exe) {
        return forward_error(exe);
    }
    return load_project().and_then([&](const Project& project) -> Result<int> {
        std::vector<const Manifest*> packages;
        if (project.workspace) {
            for (const auto& member : project.workspace->members) {
                packages.push_back(&member);
            }
        } else {
            packages.push_back(&*project.package);
        }
        const auto spec = watch::spec_for(packages, project.root_manifest().root);
        process::catch_interrupts();
        using Clock = watch::Debouncer::Clock;
        constexpr auto kPoll = std::chrono::milliseconds{300};
        watch::Debouncer debouncer{std::chrono::milliseconds{200}};
        auto seen = watch::snapshot(spec);
        auto next_poll = Clock::now() + kPoll;
        const auto lockfile = project.root_manifest().lockfile_path();
        // Polls the files when it's time; true when a change has settled. While a command runs,
        // cx.lock is left out: the command itself writes it.
        const auto changed = [&](bool running) {
            if (Clock::now() >= next_poll) {
                auto now = watch::snapshot(spec);
                auto changes = watch::changes(seen, now);
                if (running) {
                    std::erase(changes, lockfile);
                }
                if (!changes.empty()) {
                    debouncer.change(Clock::now());
                    seen = std::move(now);
                }
                next_poll = Clock::now() + kPoll;
            }
            return debouncer.ready(Clock::now());
        };
        const bool clear = !m.flag("no-clear");
        while (true) {
            debouncer.reset();
            if (clear) {
                term::clear_screen();
            }
            bool restart = false;
            int code = 0;
            for (const auto& command : *commands) {
                std::vector<std::string> argv{exe->string()};
                argv.insert(argv.end(), command.begin(), command.end());
                std::fflush(stdout);
                std::fflush(stderr);
                auto child = process::Child::spawn(argv);
                if (!child) {
                    return forward_error(child);
                }
                std::optional<int> done;
                while (!(done = child->poll())) {
                    if (process::interrupted()) {
                        child->terminate();
                        return 0;
                    }
                    // A change during a run cancels it (for `run`, stops the program).
                    if (changed(true)) {
                        child->terminate();
                        restart = true;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds{20});
                }
                if (restart || (code = *done) != 0) {
                    break; // the first failure stops the list
                }
            }
            if (restart) {
                continue;
            }
            // What the commands wrote (cx.lock) is not a change to react to.
            seen = watch::snapshot(spec);
            const auto time = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
            term::status("Watching", "{} files; last run at {:%H:%M:%S} UTC {} (Ctrl-C to stop)", seen.size(), time,
                         code == 0 ? std::string{"succeeded"} : std::format("failed with exit code {}", code));
            while (!changed(false)) {
                if (process::interrupted()) {
                    return 0;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds{20});
            }
        }
    });
}

// --- fuzz ------------------------------------------------------

/// A fuzz target and the package it belongs to.
struct FuzzTarget {
    const Manifest* package;
    Target target;
};

Result<std::vector<FuzzTarget>> find_fuzz_targets(const Context& ctx) {
    std::vector<FuzzTarget> out;
    for (const auto* p : ctx.packages()) {
        auto layout = scan_layout(*p);
        if (!layout) {
            return forward_error(layout);
        }
        for (const auto* t : layout->of(Target::Kind::Fuzz)) {
            out.push_back({p, *t});
        }
    }
    return out;
}

/// The files in a directory, to tell which ones a run added.
std::set<path> files_in(const path& dir) {
    auto files = fs::list_files(dir, false);
    return files ? std::set<path>(files->begin(), files->end()) : std::set<path>{};
}

Result<int> cmd_fuzz(const Matches& m) {
    const auto action = *m.subcommand();
    auto time = m.value("time") ? positive_number(m, "time", 1) : Result<std::size_t>{0};
    if (!time) {
        return forward_error(time);
    }
    return load_context(m).and_then([&](const Context& ctx) -> Result<int> {
        auto found = find_fuzz_targets(ctx);
        if (!found) {
            return forward_error(found);
        }
        if (action == "list") {
            for (const auto& f : *found) {
                std::println("{}", ctx.is_workspace() && ctx.packages().size() > 1
                                       ? std::format("{} ({})", f.target.name, f.package->name)
                                       : f.target.name);
            }
            return 0;
        }
        if (found->empty()) {
            return fail("there are no fuzz targets: add one to `fuzz/`, e.g. `fuzz/parse.cpp` with\n"
                        "    extern \"C\" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {{ ... }}");
        }
        std::vector<FuzzTarget> selected;
        if (m.flag("all")) {
            if (*time == 0) {
                return fail("`cx fuzz run --all` runs the targets one after the other, so it needs `--time SECS`");
            }
            selected = *found;
        } else {
            const auto name = m.positional(0);
            std::string names;
            for (const auto& f : *found) {
                names += (names.empty() ? "" : ", ") + f.target.name;
            }
            if (!name) {
                return fail("name the fuzz target: `cx fuzz {} <NAME>` (available: {})", action, names);
            }
            for (const auto& f : *found) {
                if (f.target.name == *name) {
                    selected.push_back(f);
                }
            }
            if (selected.empty()) {
                return fail("there is no fuzz target `{}` (available: {})", *name, names);
            }
            if (selected.size() > 1) {
                return fail("several members have a fuzz target `{}`; choose one with `-p <MEMBER>`", *name);
            }
        }
        if (action == "reproduce" && !m.positional(1)) {
            return fail("give the input to run: `cx fuzz reproduce {} <FILE>`", selected.front().target.name);
        }
        return context_build_options(m, ctx).and_then([&](BuildOptions options) -> Result<int> {
            if (!m.value("profile")) {
                options.profile = "fuzz";
            }
            auto profile = resolve_profile(ctx.root, options.profile);
            if (!profile) {
                return forward_error(profile);
            }
            if (!profile->fuzz) {
                return fail("fuzz targets need a profile built on `fuzz`, and `{0}` isn't one; add `inherits = "
                            "\"fuzz\"` to `[profile.{0}]`, or leave out `--profile`",
                            profile->name);
            }
            options.build_fuzz = true;
            return build(ctx.root, options).and_then([&](const BuildResult& result) -> Result<int> {
                for (const auto& [package, target] : selected) {
                    const auto* built = find_built(result, package->name);
                    const auto& features = built != nullptr ? built->features : result.resolution.root_features;
                    if (auto enabled = check_features(target, features); !enabled) {
                        return forward_error(enabled);
                    }
                    const auto program = executable_path(result.output_dir, target);
                    const auto seeds = package->root / "fuzz" / "corpus" / target.name;
                    // New inputs go to the first corpus directory: keep them out of the checked-in seeds.
                    const auto corpus = result.output_dir / "corpus" / target.name;
                    const auto artifacts = result.output_dir / "artifacts" / target.name;
                    for (const auto& dir : {corpus, artifacts}) {
                        if (auto made = fs::create_directories(dir); !made) {
                            return forward_error(made);
                        }
                    }
                    std::vector<std::string> argv = result.toolchain.runner;
                    argv.push_back(program.string());
                    if (action == "reproduce") {
                        argv.insert(argv.end(), m.trailing().begin(), m.trailing().end());
                        argv.emplace_back(*m.positional(1));
                        term::status("Reproducing", "`{}` with `{}`", target.name, *m.positional(1));
                        std::fflush(stderr);
                        return process::run(argv, {.forward_interrupt = true}).transform([](const process::Output& o) {
                            return o.exit_code;
                        });
                    }
                    if (action == "minimize") {
                        const auto minimized = result.output_dir / "corpus" / (target.name + ".min");
                        (void)fs::remove_all(minimized);
                        if (auto made = fs::create_directories(minimized); !made) {
                            return forward_error(made);
                        }
                        const auto before = files_in(corpus).size();
                        argv.insert(argv.end(), {"-merge=1", minimized.string(), corpus.string()});
                        if (fs::is_directory(seeds)) {
                            argv.push_back(seeds.string());
                        }
                        argv.insert(argv.end(), m.trailing().begin(), m.trailing().end());
                        term::status("Minimizing", "the corpus of `{}`", target.name);
                        std::fflush(stderr);
                        auto merged = process::run_checked(argv, {.forward_interrupt = true})
                                          .and_then([&](const process::Output&) { return fs::remove_all(corpus); })
                                          .and_then([&](std::uintmax_t) { return fs::rename(minimized, corpus); });
                        if (!merged) {
                            return forward_error(merged);
                        }
                        term::status("Minimized", "`{}`: {} inputs (from {} plus the seeds in `{}`)", corpus.string(),
                                     files_in(corpus).size(), before, seeds.string());
                        return 0;
                    }
                    // run
                    argv.push_back(std::format("-artifact_prefix={}/", artifacts.generic_string()));
                    // Naming each newly reached function runs the symbolizer, which takes seconds a time with a
                    // program's debug information: a short run would do little else. `-- -print_funcs=2` wins.
                    argv.emplace_back("-print_funcs=0");
                    if (*time > 0) {
                        argv.push_back(std::format("-max_total_time={}", *time));
                    }
                    argv.insert(argv.end(), m.trailing().begin(), m.trailing().end());
                    argv.push_back(corpus.string());
                    if (fs::is_directory(seeds)) {
                        argv.push_back(seeds.string());
                    }
                    const auto old_artifacts = files_in(artifacts);
                    term::status("Fuzzing", "`{}`{}", target.name,
                                 *time > 0 ? std::format(" for {}s", *time) : std::string{" (Ctrl-C stops it)"});
                    std::fflush(stderr);
                    auto run = process::run(argv, {.forward_interrupt = true});
                    if (!run) {
                        return forward_error(run);
                    }
                    for (const auto& file : files_in(artifacts)) {
                        if (!old_artifacts.contains(file)) {
                            term::note(std::format("`{}` found `{}`; run it again with `cx fuzz reproduce {} {}`",
                                                   target.name, file.filename().string(), target.name, file.string()));
                        }
                    }
                    if (run->exit_code != 0) {
                        return run->exit_code;
                    }
                }
                return 0;
            });
        });
    });
}

/// The harness of a bench: `[[bench]] harness`, else guessed from the package's dependencies.
bench::Harness bench_harness(const Target& target, const Manifest& manifest) {
    if (target.harness) {
        if (auto harness = bench::parse_harness(*target.harness)) {
            return *harness;
        }
    }
    std::vector<std::string> names;
    for (const auto* list : {&manifest.dependencies, &manifest.dev_dependencies}) {
        for (const auto& d : *list) {
            names.push_back(d.name);
        }
    }
    return bench::detect(names).value_or(bench::Harness::None);
}

Result<int> cmd_bench(const Matches& m) {
    const auto save = m.value("save-baseline");
    const auto baseline = m.value("baseline");
    std::optional<double> threshold;
    if (const auto text = m.value("threshold")) {
        if (!baseline) {
            return fail("`--threshold` compares with a baseline: add `--baseline <NAME>`");
        }
        auto parsed = bench::parse_threshold(*text);
        if (!parsed) {
            return forward_error(parsed);
        }
        threshold = *parsed;
    }
    if (m.flag("debug")) {
        if (m.flag("release")) {
            return fail_kind(ErrorKind::Usage, "`--debug` and `--release` choose different profiles; pass one");
        }
        if (const auto profile = m.value("profile"); profile && *profile != "debug") {
            return fail_kind(ErrorKind::Usage,
                             "`--debug` is the same as `--profile debug`; it cannot be combined with `--profile {}`",
                             *profile);
        }
    }
    for (const auto& name : {save, baseline}) {
        if (name) {
            if (auto checked = bench::check_baseline_name(*name); !checked) {
                return forward_error(checked);
            }
        }
    }
    return load_context(m).and_then([&](const Context& ctx) {
        const auto baselines = ctx.root.target_dir() / "bench";
        if (baseline && !fs::is_directory(baselines / *baseline)) {
            return Result<int>{fail("there is no baseline named `{}` in `{}`; save one first with `cx bench "
                                    "--save-baseline {}`",
                                    *baseline, baselines.string(), *baseline)};
        }
        return context_build_options(m, ctx).and_then([&](BuildOptions options) {
            // Benchmarks measure optimized code unless a profile is given explicitly.
            if (m.flag("debug")) {
                options.profile = "debug";
            } else if (!m.value("profile")) {
                options.profile = "release";
            }
            options.build_benches = true;
            return build(ctx.root, options).and_then([&](const BuildResult& result) -> Result<int> {
                struct Selected {
                    const Target* target;
                    const BuiltPackage* package;
                };
                std::vector<Selected> benches;
                std::vector<const Target*> all;
                for (const auto& p : result.packages) {
                    for (const auto* t : p.layout.of(Target::Kind::Bench)) {
                        all.push_back(t);
                        if (features_enabled(*t, p.features) && (!m.value("bench") || t->name == *m.value("bench"))) {
                            benches.push_back({t, &p});
                        }
                    }
                }
                if (const auto only = m.value("bench"); only && benches.empty()) {
                    return fail("no benchmark named `{}` (available: {})", *only, names_of(all));
                }
                if (benches.empty()) {
                    term::warn("no benchmarks found: add files to `benches/` (each file becomes a benchmark)");
                    return 0;
                }
                const bool json = messages::json_mode();
                const auto results_dir = result.output_dir / "bench-results";
                if (auto made = fs::create_directories(results_dir); !made) {
                    return forward_error(made);
                }
                int status = 0;
                std::vector<bench::Row> rows;
                std::vector<std::string> regressions;
                for (const auto& [target, package] : benches) {
                    const auto harness = bench_harness(*target, package->manifest);
                    // Baselines are per bench; in a workspace, per member too.
                    const auto file_name = (result.packages.size() > 1 ? package->manifest.name + "." : std::string{}) +
                                           target->name + ".json";
                    const auto output = results_dir / file_name;
                    (void)fs::remove_file(output);
                    auto args = bench::output_arguments(harness, output);
                    args.insert(args.end(), m.trailing().begin(), m.trailing().end());
                    const auto argv = firmware::run_command(result.toolchain.runner,
                                                            executable_path(result.output_dir, *target).string(), args);
                    term::status("Running", "`{}`{}", target->name,
                                 harness == bench::Harness::None ? std::string{}
                                                                 : std::format(" ({})", bench::to_string(harness)));
                    std::fflush(stderr);
                    // With --message-format json, stdout only carries JSON: the bench's output goes to stderr.
                    auto run = process::run(argv, {.stdout_to_stderr = json,
                                                   .env = {{std::string{bench::kOutputVariable}, output.string()}}});
                    if (!run) {
                        return forward_error(run);
                    }
                    if (run->exit_code != 0) {
                        status = status != 0 ? status : run->exit_code;
                        continue;
                    }
                    if (harness == bench::Harness::None) {
                        if (save || baseline) {
                            term::warn(std::format("`{0}` has no benchmark framework cx can read, so it has no "
                                                   "results to save or compare; set `harness` in its `[[bench]]` "
                                                   "entry (`name = \"{0}\"`)",
                                                   target->name));
                        }
                        continue;
                    }
                    auto text = fs::read_file(output);
                    if (!text) {
                        term::warn(std::format(
                            "`{}` wrote no results to `{}`{}", target->name, output.string(),
                            harness == bench::Harness::Nanobench
                                ? "; with nanobench, render `ankerl::nanobench::templates::json()` to the file "
                                  "named by the environment variable `CX_BENCH_OUTPUT`"
                                : ""));
                        continue;
                    }
                    auto measured = bench::parse_results(harness, *text)
                                        .transform_error(context(std::format("failed to read the results of `{}` "
                                                                             "in `{}`",
                                                                             target->name, output.string())));
                    if (!measured) {
                        return forward_error(measured);
                    }
                    std::vector<bench::Measurement> before;
                    if (baseline) {
                        const auto stored = baselines / *baseline / file_name;
                        if (fs::is_regular_file(stored)) {
                            auto read = fs::read_file(stored).and_then(
                                [](const std::string& t) { return bench::read_baseline(t); });
                            if (!read) {
                                return fail("failed to read the baseline `{}`: {}", stored.string(),
                                            read.error().message());
                            }
                            before = std::move(*read);
                        } else {
                            term::warn(
                                std::format("the baseline `{}` has no results for `{}`", *baseline, target->name));
                        }
                    }
                    const auto compared = bench::compare(before, *measured);
                    for (const auto& row : compared) {
                        if (json) {
                            messages::emit(bench::message(target->name, row, baseline ? baseline : std::nullopt));
                        }
                        if (threshold && bench::exceeds(row, *threshold)) {
                            regressions.push_back(std::format("{} ({})", row.name, bench::format_change(*row.change)));
                        }
                    }
                    rows.insert(rows.end(), compared.begin(), compared.end());
                    if (save) {
                        const auto dir = baselines / *save;
                        auto written = fs::create_directories(dir).and_then(
                            [&] { return fs::write_file(dir / file_name, bench::write_baseline(*measured)); });
                        if (!written) {
                            return forward_error(written);
                        }
                    }
                }
                if (baseline && !json && !rows.empty()) {
                    std::print("{}", bench::table(*baseline, rows));
                    std::fflush(stdout);
                }
                if (save) {
                    term::status("Saved", "baseline `{}` in `{}`", *save, (baselines / *save).string());
                }
                if (!regressions.empty()) {
                    return fail("{} {} slower than the {}% threshold: {}", regressions.size(),
                                regressions.size() == 1 ? "benchmark got" : "benchmarks got", *threshold * 100.0, [&] {
                                    std::string out;
                                    for (const auto& r : regressions) {
                                        out += (out.empty() ? "" : ", ") + r;
                                    }
                                    return out;
                                }());
                }
                return status;
            });
        });
    });
}

/// The build tree of a profile's output directory that was built last: CMake's `build/` or the
/// Ninja backend's `cx-ninja/` (`cx-ninja/` when neither exists yet: the default backend's).
path newest_build_tree(const path& output_dir) {
    const auto cmake = output_dir / "build" / "compile_commands.json";
    const auto ninja = output_dir / ninja_gen::kBuildDir / "compile_commands.json";
    std::error_code a;
    std::error_code b;
    const auto cmake_time = std::filesystem::last_write_time(cmake, a);
    const auto ninja_time = std::filesystem::last_write_time(ninja, b);
    if (!a && (b || cmake_time > ninja_time)) {
        return output_dir / "build";
    }
    return output_dir / ninja_gen::kBuildDir;
}

/// `cx clean --gc`: target/ directories of profiles that no longer exist, and of
/// `--target` triples not built for 90 days.
Result<int> clean_stale(const Manifest& root) {
    const auto target = root.target_dir();
    // A profile's build tree: CMake's `build/` or the Ninja backend's `cx-ninja/`.
    const auto is_profile_dir = [](const path& dir) {
        return fs::is_directory(dir / "build") || fs::is_directory(dir / ninja_gen::kBuildDir);
    };
    const auto known = [&](const std::string& name) {
        return is_builtin_profile(name) || root.profiles.contains(name);
    };
    std::vector<path> stale;
    const auto now = cache::now();
    std::error_code ec;
    for (std::filesystem::directory_iterator it{target, ec}; !ec && it != std::filesystem::directory_iterator{};
         it.increment(ec)) {
        const auto dir = it->path();
        const auto name = dir.filename().string();
        if (!it->is_directory(ec) || name == "cx" || name == "package" || name == "doc") {
            continue;
        }
        if (is_profile_dir(dir)) {
            if (!known(name)) {
                stale.push_back(dir); // a profile that was removed from cx.toml
            }
            continue;
        }
        // target/<triple>/<profile>/: stale when none of its builds is recent.
        bool recent = false;
        bool has_builds = false;
        for (std::filesystem::directory_iterator sub{dir, ec}; !ec && sub != std::filesystem::directory_iterator{};
             sub.increment(ec)) {
            if (!is_profile_dir(sub->path())) {
                continue;
            }
            has_builds = true;
            std::error_code e;
            auto stamp = sub->path() / "build" / "cx-configure.stamp";
            if (!fs::exists(stamp)) {
                stamp = sub->path() / ninja_gen::kBuildDir / "build.ninja";
            }
            const auto t = std::filesystem::last_write_time(fs::exists(stamp) ? stamp : sub->path(), e);
            const auto when = e ? 0 : fs::unix_seconds(t);
            recent = recent || when > now - 90LL * 24 * 60 * 60;
        }
        if (has_builds && !recent) {
            stale.push_back(dir);
        }
    }
    std::uintmax_t files = 0;
    for (const auto& dir : stale) {
        auto removed = fs::remove_all(dir);
        if (!removed) {
            return forward_error(removed);
        }
        files += *removed;
        term::status("Removing", "`{}`", dir.string());
    }
    term::status("Removed", "{} stale director{} ({} files)", stale.size(), stale.size() == 1 ? "y" : "ies", files);
    return 0;
}

Result<int> cmd_clean(const Matches& m) {
    return load_project().and_then([&](const Project& project) {
        if (m.flag("gc")) {
            if (m.flag("release") || m.flag("debug") || m.value("profile") || m.value("target")) {
                return Result<int>{fail("`--gc` can't be combined with `--release`, `--debug`, `--profile` or `--target`")};
            }
            return clean_stale(project.root_manifest());
        }
        // A workspace has one target/ at its root.
        auto dir = project.root_manifest().target_dir();
        if (const auto triple = m.value("target")) {
            if (!is_valid_triple(*triple)) {
                return Result<int>{fail("invalid target `{}`", *triple)};
            }
            dir /= *triple;
        }
        const int chosen = (m.flag("release") ? 1 : 0) + (m.flag("debug") ? 1 : 0) + (m.value("profile") ? 1 : 0);
        if (chosen > 1) {
            return Result<int>{fail("use only one of `--release`, `--debug` and `--profile`")};
        }
        if (m.flag("release")) {
            dir /= "release";
        } else if (m.flag("debug")) {
            dir /= "debug";
        } else if (const auto profile = m.value("profile")) {
            if (!is_valid_profile_name(*profile)) {
                return Result<int>{fail("invalid profile name `{}`", *profile)};
            }
            dir /= *profile;
        }
        return fs::remove_all(dir).transform([&](std::uintmax_t removed) {
            term::status("Removed", "{} files from `{}`", removed, dir.string());
            return 0;
        });
    });
}

// --- cache ------------------------------------------------------------------

/// `cx cache info|gc|clean`.
Result<int> cmd_cache(const Matches& m) {
    const auto action = *m.subcommand();
    std::vector<cache::Kind> kinds;
    for (const auto& k : m.values("kind")) {
        auto kind = cache::parse_kind(k);
        if (!kind) {
            return forward_error(kind);
        }
        kinds.push_back(*kind);
    }
    auto root = fs::cache_dir();
    if (!root) {
        return forward_error(root);
    }
    auto entries = cache::scan(*root, provision::pinned_tool_dirs());
    if (!entries) {
        return forward_error(entries);
    }
    const bool dry_run = m.flag("dry-run");
    const auto remove = [&](const std::vector<const cache::Entry*>& chosen) -> Result<int> {
        std::uintmax_t bytes = 0;
        for (const auto* e : chosen) {
            bytes += e->size;
            if (term::verbose() || dry_run) {
                term::status(dry_run ? "Would remove" : "Removing", "{} ({})", e->key, cache::format_size(e->size));
            }
        }
        if (dry_run) {
            term::status("Summary", "{} entries, {}, would be removed", chosen.size(), cache::format_size(bytes));
            return 0;
        }
        return cache::remove_entries(chosen).transform([&](std::uintmax_t freed) {
            term::status("Removed", "{} cache entries, {}", chosen.size(), cache::format_size(freed));
            return 0;
        });
    };
    if (action == "info") {
        std::println("{}", root->string());
        std::uintmax_t total = 0;
        for (auto kind : cache::all_kinds()) {
            std::size_t count = 0;
            std::uintmax_t size = 0;
            std::int64_t oldest = 0;
            for (const auto& e : *entries) {
                if (e.kind == kind) {
                    ++count;
                    size += e.size;
                    oldest = oldest == 0 ? e.last_use : std::min(oldest, e.last_use);
                }
            }
            total += size;
            const auto age = count == 0 ? std::string{"-"}
                                        : std::format("{}d", std::max<std::int64_t>(0, (cache::now() - oldest) / 86400));
            std::println("  {} {:>6} entries {:>11}   oldest use: {}", term::paint_padded(cache::to_string(kind), 10,
                                                                                         term::Style::Bold, term::Stream::Out),
                         count, cache::format_size(size), age);
        }
        std::println("  {} {:>26}", term::paint_padded("total", 10, term::Style::Bold, term::Stream::Out),
                     cache::format_size(total));
        return 0;
    }
    if (action == "gc") {
        cache::GcOptions options{.now = cache::now()};
        if (const auto age = m.value("max-age")) {
            auto parsed = cache::parse_age(*age);
            if (!parsed) {
                return forward_error(parsed);
            }
            options.max_age = *parsed;
        }
        if (const auto size = m.value("max-size")) {
            auto parsed = cache::parse_size(*size);
            if (!parsed) {
                return forward_error(parsed);
            }
            options.max_size = *parsed;
        }
        options.kinds = kinds;
        // Offline, only remove what an offline build can make again without the network.
        if (http::offline() && options.kinds.empty()) {
            options.kinds = {cache::Kind::Artifacts, cache::Kind::Install, cache::Kind::Scripts};
            term::note("offline: only compiled dependencies, install trees and script builds are removed");
        }
        return remove(cache::select(*entries, options, cache::current_project_keep()));
    }
    if (action == "clean") {
        std::vector<const cache::Entry*> chosen;
        for (const auto& e : *entries) {
            if (kinds.empty() || std::ranges::contains(kinds, e.kind)) {
                chosen.push_back(&e);
            }
        }
        return remove(chosen);
    }
    return fail("unknown subcommand `cx cache {}`", action);
}

// --- add / remove / update ------------------------------------------------

/// Resolves what the current directory belongs to: the package, or its whole workspace.
Result<Resolution> resolve_project() {
    return load_project().and_then([](const Project& project) {
        if (project.workspace) {
            return resolve(workspace_root_manifest(*project.workspace, {}));
        }
        return resolve(*project.package);
    });
}

/// Where `cx add` and `cx remove` edit the manifest: `cx.toml`, or with `--script FILE` the
/// manifest embedded in a script.
struct ManifestDoc {
    Manifest manifest;
    std::optional<path> script;

    /// Relative `--path` dependencies are written relative to this directory.
    [[nodiscard]] path base() const { return script ? script->parent_path() : manifest.root; }

    [[nodiscard]] Result<std::string> read() const {
        if (!script) {
            return fs::read_file(manifest.manifest_path());
        }
        return fs::read_file(*script)
            .and_then([](const std::string& source) { return script::find_block(source); })
            .transform([](const std::optional<script::Block>& block) { return block ? block->toml : std::string{}; });
    }

    [[nodiscard]] Result<void> write(const std::string& text) const {
        if (!script) {
            return fs::write_file(manifest.manifest_path(), text);
        }
        // The atomic write makes a new file: keep the script's permissions (its executable bit).
        std::error_code ec;
        const auto permissions = std::filesystem::status(*script, ec).permissions();
        return fs::read_file(*script).and_then([&](const std::string& source) {
            return script::find_block(source)
                .and_then([&](const std::optional<script::Block>& block) {
                    return fs::write_file(*script, script::replace_block(source, block, text));
                })
                .transform([&] {
                    std::error_code ignored;
                    std::filesystem::permissions(*script, permissions, ignored);
                });
        });
    }

    /// Resolves the manifest as it is now on disk.
    [[nodiscard]] Result<Resolution> resolve_again(const ResolveOptions& options = {}) const {
        if (!script) {
            return resolve_project();
        }
        return script::prepare(*script).and_then(
            [&](const script::Prepared& prepared) { return resolve(prepared.manifest, options); });
    }
};

Result<ManifestDoc> manifest_doc(const Matches& m, std::string_view command) {
    if (const auto file = m.value("script")) {
        return script::prepare(*file).transform([](script::Prepared prepared) {
            return ManifestDoc{.manifest = std::move(prepared.manifest), .script = prepared.file};
        });
    }
    return load_current(command).transform(
        [](Manifest manifest) { return ManifestDoc{.manifest = std::move(manifest), .script = std::nullopt}; });
}

/// Writes `updated` to the manifest and re-resolves; restores the original on failure.
/**
 * @brief After `cx add`: warns when the new dependency compiles CUDA or HIP code and no toolkit is found.
 *
 * Only a warning: the toolkit may be found by other means when CMake configures. GPU sources
 * behind features the dependency doesn't enable don't count.
 *
 * @param pkg The added dependency, as resolved
 */
void warn_missing_gpu_toolkit(const ResolvedPackage& pkg) {
    if (!pkg.manifest) {
        return;
    }
    auto layout = scan_layout(*pkg.manifest);
    if (!layout) {
        return;
    }
    drop_disabled_gpu_sources(*layout, *pkg.manifest, pkg.features);
    const auto env_set = [](const char* name) {
        const char* value = std::getenv(name);
        return value != nullptr && *value != '\0';
    };
    if (layout->uses_cuda && !process::find_program("nvcc") && !env_set("CUDACXX")) {
        term::warn(std::format("`{}` has CUDA sources, and no CUDA toolkit was found (no `nvcc` in PATH, no "
                               "`CUDACXX`); install the CUDA toolkit before building",
                               pkg.name));
    }
    if (layout->uses_hip && !process::find_program("hipcc") && !env_set("ROCM_PATH") && !env_set("HIPCXX") &&
        !fs::is_directory("/opt/rocm")) {
        term::warn(std::format("`{}` has HIP sources, and no ROCm installation was found (no `hipcc` in PATH, no "
                               "`ROCM_PATH`); install ROCm before building",
                               pkg.name));
    }
}

/**
 * @brief Warns when the index lists where a version builds, and this machine isn't among it.
 *
 * @param registry The registry's configured name, or none for the default one
 * @param name The added package
 * @param version Its resolved version
 */
void warn_other_platform(const std::optional<std::string>& registry, const std::string& name, const Version& version) {
    (void)registry::registry_url(registry)
        .and_then([&](const std::string& url) { return discover::open_index(url, registry); })
        .and_then([&](registry::Index index) {
            return index.versions(name, true).transform([&](const std::vector<registry::IndexVersion>* versions) {
                const auto entry = std::ranges::find(*versions, version, &registry::IndexVersion::version);
                if (entry == versions->end() || registry::builds_on(*entry, cfg::host())) {
                    return;
                }
                std::string list;
                for (const auto& platform : entry->platforms) {
                    list += std::format("{}`{}`", list.empty() ? "" : ", ", platform);
                }
                term::warn(std::format("`{}` {} is only known to build on {}, not on this machine; see "
                                       "`[target.<platform>.dependencies]` (`cx add --platform`)",
                                       name, version, list));
            });
        });
}

Result<Resolution> apply_manifest_change(const ManifestDoc& doc, const std::string& original,
                                         const std::string& updated) {
    return doc.write(updated)
        .and_then([&] { return doc.resolve_again(); })
        .or_else([&](Error error) -> Result<Resolution> {
            (void)doc.write(original);
            return std::unexpected(std::move(error));
        });
}

Result<void> validate_add(const Matches& m, const Manifest& manifest, const std::string& name) {
    if (!is_valid_package_name(name)) {
        return fail("invalid dependency name `{}`: {}", name, package_name_rule(name));
    }
    if (name == manifest.name) {
        return fail("cannot add `{}` as a dependency of itself", name);
    }
    const auto git = m.value("git");
    const int sources = (git ? 1 : 0) + (m.value("path") ? 1 : 0) + (m.flag("system") ? 1 : 0) +
                        (m.flag("vcpkg") ? 1 : 0) + (m.value("conan") ? 1 : 0) + (m.value("xmake") ? 1 : 0);
    if (sources > 1) {
        return fail("specify at most one source for `{0}`:\n"
                    "  cx add {0}[@<REQ>]                   (registry)\n"
                    "  cx add {0} --git <URL> [--tag <TAG> | --branch <BRANCH> | --rev <REV>]\n"
                    "  cx add {0} --path <PATH>\n"
                    "  cx add {0} --system [--package <CMAKE_PACKAGE>]\n"
                    "  cx add {0} --vcpkg [--package <CMAKE_PACKAGE>]\n"
                    "  cx add {0} --conan [<REFERENCE>] [--remote <REMOTE>]\n"
                    "  cx add {0} --xmake [<SPEC>]",
                    name);
    }
    if (m.value("remote") && !m.value("conan")) {
        return fail("`--remote` requires `--conan`");
    }
    if ((m.value("build-system") || !m.values("lib").empty()) && !git && !m.value("path")) {
        return fail("`--build-system` and `--lib` require `--git` or `--path`");
    }
    if (m.value("registry") && sources != 0) {
        return fail("`--registry` is only for registry dependencies");
    }
    const int refs = (m.value("tag") ? 1 : 0) + (m.value("branch") ? 1 : 0) + (m.value("rev") ? 1 : 0);
    if (refs > 1) {
        return fail("use only one of `--tag`, `--branch` and `--rev`");
    }
    if (refs > 0 && !git) {
        return fail("`--tag`, `--branch` and `--rev` require `--git`");
    }
    if ((m.value("package") || !m.values("component").empty()) && !m.flag("system") && !m.flag("vcpkg") &&
        !m.value("conan")) {
        return fail("`--package` and `--component` require `--system`, `--vcpkg` or `--conan`");
    }
    const bool dev = m.flag("dev");
    const auto& other = dev ? manifest.dependencies : manifest.dev_dependencies;
    if (std::ranges::contains(other, name, &Dependency::name)) {
        return fail("`{}` is already in [{}]; remove it from there first", name,
                    dev ? "dependencies" : "dev-dependencies");
    }
    return {};
}

/// Renders the inline table for `cx add`, e.g. `{ git = "...", tag = "v1" }`.
Result<std::string> dependency_inline_table(const Matches& m, const path& base,
                                            const std::optional<std::string>& requirement) {
    std::vector<std::string> fields;
    const auto field = [&](std::string_view key, const std::string& value) {
        fields.push_back(std::format("{} = {}", key, toml::quote(value)));
    };
    const auto list_field = [&](std::string_view key, const std::vector<std::string>& values) {
        if (values.empty()) {
            return;
        }
        std::string list;
        for (const auto& v : values) {
            list += (list.empty() ? "" : ", ") + toml::quote(v);
        }
        fields.push_back(std::format("{} = [{}]", key, list));
    };

    Result<void> source;
    if (const auto git = m.value("git")) {
        field("git", *git);
        for (std::string_view ref : {"tag", "branch", "rev"}) {
            if (const auto v = m.value(ref)) {
                field(ref, *v);
            }
        }
    } else if (const auto dep_path = m.value("path")) {
        // Store relative paths relative to the manifest, not the current directory.
        const path p{*dep_path};
        auto stored = p.is_absolute()
                          ? Result<path>{p}
                          : fs::absolute(p).and_then([&](const path& abs) { return fs::relative(abs, base); });
        source = std::move(stored).transform([&](const path& value) { field("path", value.generic_string()); });
    } else if (const auto module = m.value("pkg-config")) {
        // A system library found through its .pc file.
        fields.emplace_back("system = true");
        field("pkg-config", *module);
        if (const auto v = m.value("version")) {
            field("version", *v);
        }
    } else if (m.flag("system")) {
        if (const auto package = m.value("package")) {
            fields.push_back("system = " + toml::quote(*package));
        } else {
            fields.emplace_back("system = true");
        }
        if (const auto v = m.value("version")) {
            field("version", *v);
        }
        list_field("components", m.values("component"));
    } else if (const auto conan = m.value("conan")) {
        // `--conan <REFERENCE>`, or `--conan` alone for any version (or `--version`).
        if (conan->empty()) {
            fields.emplace_back("conan = true");
            if (const auto v = m.value("version")) {
                field("version", *v);
            }
        } else {
            field("conan", *conan);
        }
        if (const auto remote = m.value("remote")) {
            field("remote", *remote);
        }
        if (const auto package = m.value("package")) {
            field("package", *package);
        }
        list_field("components", m.values("component"));
    } else if (const auto xmake = m.value("xmake")) {
        if (xmake->empty()) {
            fields.emplace_back("xmake = true");
        } else {
            field("xmake", *xmake);
        }
        if (const auto v = m.value("version")) {
            field("version", *v);
        }
    } else if (m.flag("vcpkg")) {
        fields.emplace_back("vcpkg = true");
        if (const auto package = m.value("package")) {
            field("package", *package);
        }
        if (const auto v = m.value("version")) {
            field("version", *v);
        }
        list_field("components", m.values("component"));
    } else {
        field("version", requirement.value_or("*"));
        if (const auto registry = m.value("registry")) {
            field("registry", *registry);
        }
    }
    return source.transform([&] {
        // `--features a,b` and repeated `--features` both work.
        list_field("features", feature_selection(m).features);
        if (m.flag("optional")) {
            fields.emplace_back("optional = true");
        }
        if (m.flag("no-default-features")) {
            fields.emplace_back("default-features = false");
        }
        list_field("targets", m.values("target"));
        list_field("options", m.values("option"));
        if (const auto build_system = m.value("build-system")) {
            field("build-system", *build_system);
        }
        list_field("libs", m.values("lib"));
        if (m.flag("public")) {
            fields.emplace_back("public = true");
        }
        // A registry dependency with nothing else is written in the short form: name = "^1.2".
        if (fields.size() == 1 && fields[0].starts_with("version = ")) {
            return fields[0].substr(10);
        }
        std::string table = "{ ";
        for (std::size_t i = 0; i < fields.size(); ++i) {
            table += (i == 0 ? "" : ", ") + fields[i];
        }
        return table + " }";
    });
}

/// Replaces `version = "*"` in an inline table with `version = <requirement>`.
std::string replace_version(std::string table, std::string_view requirement) {
    constexpr std::string_view kStar = "version = \"*\"";
    if (auto pos = table.find(kStar); pos != std::string::npos) {
        table.replace(pos, kStar.size(), std::format("version = {}", requirement));
    }
    return table;
}

Result<int> cmd_add(const Matches& m) {
    // `cx add fmt@^11` is shorthand for `cx add fmt --version ^11`.
    auto spec = *m.positional(0);
    std::optional<std::string> requirement = m.value("version");
    if (const auto at = spec.find('@'); at != std::string::npos) {
        if (requirement) {
            return fail("give the version either as `{}` or with `--version`, not both", spec);
        }
        requirement = spec.substr(at + 1);
        spec.resize(at);
    }
    const std::string name = spec;
    const bool external = m.flag("system") || m.flag("vcpkg") || m.value("conan") || m.value("xmake");
    const bool registry = !m.value("git") && !m.value("path") && !external;
    const bool dev = m.flag("dev");
    const auto platform = m.value("platform");
    // `--platform 'cfg(windows)'` adds to [target.'cfg(windows)'.dependencies].
    Dependency declared;
    declared.platform = platform;
    const bool build_dep = m.flag("build");
    const std::string section = build_dep ? std::string{"build-dependencies"} : dependency_section(declared, dev);

    return manifest_doc(m, "add").and_then([&](const ManifestDoc& doc) {
        const Manifest& manifest = doc.manifest;
        if (build_dep && (dev || platform || m.flag("public") || m.flag("optional"))) {
            return Result<int>{fail("`--build` can't be combined with `--dev`, `--platform`, `--public` or `--optional`")};
        }
        const auto& existing = build_dep ? manifest.build_dependencies
                               : dev     ? manifest.dev_dependencies
                                         : manifest.dependencies;
        const auto found = std::ranges::find(existing, name, &Dependency::name);
        const bool replacing = found != existing.end();
        if (replacing && found->platform != platform) {
            return Result<int>{fail("`{}` is already declared in [{}]; remove it first with `cx remove {}{}`", name,
                                    dependency_section(*found, dev), name, dev ? " --dev" : "")};
        }
        if (platform) {
            if (auto checked = cfg::check_key(*platform); !checked) {
                return Result<int>{std::unexpected(checked.error())};
            }
        }
        if (dev && m.flag("public")) {
            return Result<int>{fail("`--public` applies to [dependencies], not dev-dependencies")};
        }
        return validate_add(m, manifest, name)
            .and_then([&] {
                if (requirement && (m.value("conan") || m.value("xmake"))) {
                    return Result<void>{}; // Conan's and xrepo's own version syntax
                }
                if (requirement && !registry && !m.flag("system") && !m.flag("vcpkg")) {
                    // With git/path the version is what the source provides; it must be exact.
                    return Version::parse(*requirement).transform([](const Version&) {});
                }
                return requirement ? VersionSet::parse_requirement(*requirement).transform([](const VersionSet&) {})
                                   : Result<void>{};
            })
            .and_then([&] { return dependency_inline_table(m, doc.base(), requirement); })
            .and_then([&](const std::string& table) {
                return doc.read().and_then([&](const std::string& original) {
                    return upsert_dependency(original, section, name, table)
                        .and_then(
                            [&](const std::string& updated) { return apply_manifest_change(doc, original, updated); })
                        .and_then([&](const Resolution& resolution) -> Result<std::string> {
                            // Without an explicit requirement, pin to the resolved version: "^1.4.2".
                            const auto* pkg = resolution.find(name);
                            if (pkg != nullptr) {
                                warn_missing_gpu_toolkit(*pkg);
                            }
                            if (registry && pkg != nullptr && pkg->version && !platform) {
                                warn_other_platform(m.value("registry"), name, *pkg->version);
                            }
                            if (!registry || requirement || pkg == nullptr || !pkg->version) {
                                return std::string{};
                            }
                            const auto caret = std::format("\"^{}\"", pkg->version->release());
                            const auto pinned = table == "\"*\"" ? caret : replace_version(table, caret);
                            return doc.read()
                                .and_then([&](const std::string& current) {
                                    return upsert_dependency(current, section, name, pinned);
                                })
                                .and_then([&](const std::string& updated) { return doc.write(updated); })
                                .transform([&] { return std::format(" v{}", *pkg->version); });
                        });
                });
            })
            .transform([&](const std::string& version) {
                term::status(replacing ? "Updated" : "Adding", "{}{} to {}", name, version, section);
                return 0;
            });
    });
}

Result<int> cmd_remove(const Matches& m) {
    const auto name = *m.positional(0);
    const bool dev = m.flag("dev");
    return manifest_doc(m, "remove").and_then([&](const ManifestDoc& doc) {
        const Manifest& manifest = doc.manifest;
        // A dependency in [target.<platform>.dependencies] is removed from there.
        const auto& existing = dev ? manifest.dev_dependencies : manifest.dependencies;
        const auto found = std::ranges::find(existing, name, &Dependency::name);
        const bool build_dep = !dev && found == existing.end() &&
                               std::ranges::contains(manifest.build_dependencies, name, &Dependency::name);
        const auto section = found != existing.end() ? dependency_section(*found, dev)
                             : build_dep             ? std::string{"build-dependencies"}
                                                     : std::string{dev ? "dev-dependencies" : "dependencies"};
        return doc.read()
            .and_then([&](const std::string& original) {
                return remove_dependency(original, section, name).and_then([&](const std::string& updated) {
                    return apply_manifest_change(doc, original, updated);
                });
            })
            .transform([&](const Resolution&) {
                term::status("Removing", "{} from {}", name, section);
                return 0;
            });
    });
}

Result<int> cmd_upgrade(const Matches& m);

Result<int> cmd_update(const Matches& m) {
    // `cx update --upgrade` is `cx upgrade`, as `uv lock --upgrade` raises what uv may pick.
    if (m.flag("upgrade")) {
        for (std::string_view other : {"precise", "resolution", "script", "exclude-newer", "cooldown"}) {
            if (m.flag(other)) {
                return fail_kind(ErrorKind::Usage, "`--upgrade` can't be combined with `--{}`", other);
            }
        }
        return cmd_upgrade(m);
    }
    for (std::string_view only : {"incompatible", "dry-run"}) {
        if (m.flag(only)) {
            return fail_kind(ErrorKind::Usage, "`--{0}` only applies with `--upgrade`: `cx update --upgrade --{0}`",
                             only);
        }
    }
    ResolveOptions options;
    options.update_packages = m.trailing();
    options.update = options.update_packages.empty();
    if (const auto resolution = m.value("resolution")) {
        if (*resolution != "lowest" && *resolution != "highest") {
            return fail("unknown `--resolution` value `{}` (expected `highest` or `lowest`)", *resolution);
        }
        options.lowest = *resolution == "lowest";
    }
    // `--precise`: one package at exactly that version, everything else kept as locked.
    if (const auto precise = m.value("precise")) {
        if (options.update_packages.size() != 1) {
            return fail_kind(ErrorKind::Usage,
                             "`--precise {}` needs exactly one package: `cx update <NAME> --precise "
                             "{}`",
                             *precise, *precise);
        }
        if (options.lowest) {
            return fail_kind(ErrorKind::Usage, "`--precise` picks the version itself; leave out `--resolution`");
        }
        auto version = Version::parse(*precise);
        if (!version) {
            return fail_kind(ErrorKind::Usage, "`--precise {}` must be an exact version such as `1.3.1`: {}", *precise,
                             version.error().message());
        }
        options.precise = std::pair{options.update_packages.front(), *version};
    }
    // `--exclude-newer` and `--cooldown` replace `[resolver]`'s settings for this run.
    if (const auto newer = m.value("exclude-newer")) {
        auto seconds = time::parse_rfc3339(*newer);
        if (!seconds) {
            return fail_kind(ErrorKind::Usage, "`--exclude-newer`: {}", seconds.error().message());
        }
        options.exclude_newer = ResolverTime{.seconds = *seconds, .text = *newer};
    }
    if (const auto cooldown = m.value("cooldown")) {
        auto seconds = time::parse_duration(*cooldown);
        if (!seconds) {
            return fail_kind(ErrorKind::Usage, "`--cooldown`: {}", seconds.error().message());
        }
        options.cooldown = ResolverTime{.seconds = *seconds, .text = *cooldown};
    }
    // A script's resolution goes into `<file>.lock` next to it.
    if (const auto file = m.value("script")) {
        return script::prepare(*file).and_then([&](const script::Prepared& prepared) {
            return resolve(prepared.manifest, options)
                .and_then([&](const Resolution&) { return fs::read_file(prepared.manifest.lockfile_path()); })
                .and_then([&](const std::string& lock) { return fs::write_file(prepared.lockfile, lock); })
                .transform([&] {
                    term::status("Locked", "`{}`", prepared.lockfile.string());
                    return 0;
                });
        });
    }
    return load_context(m).and_then([&](const Context& ctx) -> Result<int> {
        const auto& manifest = ctx.root;
        for (const auto& name : options.update_packages) {
            const auto is_dep = [&](const std::vector<Dependency>& deps) {
                return std::ranges::contains(deps, name, &Dependency::name);
            };
            const bool declared = std::ranges::any_of(ctx.packages(), [&](const Manifest* p) {
                return is_dep(p->dependencies) || is_dep(p->dev_dependencies);
            });
            auto lock = load_lockfile(manifest.lockfile_path());
            if (!declared && (!lock || lock->find(name) == nullptr)) {
                return fail("package `{}` is not a dependency of `{}`", name,
                            ctx.is_workspace() ? std::string{"the workspace"} : manifest.name);
            }
        }
        return resolve(manifest, options).and_then([&](const Resolution& res) -> Result<int> {
            if (options.precise) {
                // A constraint never pulls a package in: say so when nothing depends on it.
                const auto* pkg = res.find(options.precise->first);
                if (pkg == nullptr || !pkg->version) {
                    return fail("`{}` is not a registry or git dependency in the graph, so `--precise` has nothing to "
                                "change",
                                options.precise->first);
                }
            }
            // Conan's and xrepo's pins are chosen again at the next build.
            if (auto forgotten = conan_xmake::forget_pins(manifest.root, res, options.update_packages); !forgotten) {
                return forward_error(forgotten);
            }
            term::status("Finished", "dependencies are up to date");
            return 0;
        });
    });
}

// --- lock --------------------------------------------------------

/// "v1.2.0" or "v1.2.0 (abcdef012345)".
std::string locked_text(const LockedPackage& p) {
    return p.commit ? std::format("v{} ({})", p.version, p.commit->substr(0, 12)) : "v" + p.version;
}

/// `cx lock --merge BASE OURS THEIRS`: git's merge driver. Merges entry by entry and writes
/// the result to OURS. It can't solve: while git merges, the work tree's cx.toml may not be
/// merged yet, so the next command that resolves (or `cx lock`) checks the result.
Result<int> lock_merge(const Matches& m) {
    const auto base = m.positional(0);
    const auto ours = m.positional(1);
    const auto theirs = m.positional(2);
    if (!base || !ours || !theirs) {
        return fail("`cx lock --merge` takes the base, ours and theirs files: configure git with\n  git config "
                    "merge.cx-lock.driver \"cx lock --merge %O %A %B\"");
    }
    const auto read = [](const std::string& file) -> Result<Lockfile> {
        return fs::read_file(file).and_then([&](const std::string& text) -> Result<Lockfile> {
            if (has_conflict_markers(text)) {
                return parse_conflicted_lockfile(text).transform(
                    [](const ConflictedLockfile& c) { return merge_lockfiles(c.ours, c.theirs, c.base).merged; });
            }
            return parse_lockfile_text(text)
                .transform_error(in_source(file, text))
                .transform_error(context(std::format("`{}` is malformed", file)));
        });
    };
    auto base_lock = read(*base);
    auto ours_lock = read(*ours);
    auto theirs_lock = read(*theirs);
    for (auto* r : {&base_lock, &ours_lock, &theirs_lock}) {
        if (!*r) {
            return forward_error(*r);
        }
    }
    auto merge = merge_lockfiles(*ours_lock, *theirs_lock, *base_lock);
    if (!merge.conflicts.empty()) {
        std::string names;
        for (const auto& name : merge.conflicts) {
            names += (names.empty() ? "`" : ", `") + name + "`";
        }
        return fail("both sides changed {} to different commits; resolve cx.toml, then run `cx lock` (git leaves "
                    "cx.lock conflicted)",
                    names);
    }
    for (const auto& other : merge.alternatives) {
        if (const auto* won = merge.merged.find(other.name)) {
            term::status("Merging", "{} {} (not {})", other.name, locked_text(*won), locked_text(other));
        }
    }
    return fs::write_file(*ours, serialize_lockfile(merge.merged)).transform([] { return 0; });
}

Result<int> cmd_lock(const Matches& m) {
    if (m.flag("merge")) {
        if (m.flag("check")) {
            return fail("use either `--merge` or `--check`, not both");
        }
        return lock_merge(m);
    }
    if (m.positional(0)) {
        return fail("`cx lock` takes files only with `--merge`");
    }
    return load_project().and_then([&](const Project& project) -> Result<int> {
        Manifest root = project.workspace ? workspace_root_manifest(*project.workspace, {}) : *project.package;
        ResolveOptions options;
        options.locked = m.flag("check");
        const auto file = root.lockfile_path();
        std::optional<ConflictedLockfile> sides;
        if (fs::exists(file)) {
            auto text = fs::read_file(file);
            if (!text) {
                return forward_error(text);
            }
            if (has_conflict_markers(*text)) {
                if (options.locked) {
                    return fail("`{}` has merge conflicts; run `cx lock` to resolve them", file.string());
                }
                auto parsed = parse_conflicted_lockfile(*text);
                if (!parsed) {
                    return forward_error(parsed);
                }
                sides = std::move(*parsed);
                auto merge = merge_lockfiles(sides->ours, sides->theirs, sides->base);
                options.lockfile = std::move(merge.merged);
                options.lock_alternatives = std::move(merge.alternatives);
                // Both sides moved a git dependency: its commits can't be ordered, so resolve the ref again.
                options.update_packages = std::move(merge.conflicts);
            }
        }
        return resolve(root, options).transform([&](const Resolution& resolution) {
            if (sides) {
                // Where the sides differed, say which one's choice was kept.
                for (const auto& chosen : resolution.lockfile.packages) {
                    const auto* a = sides->ours.find(chosen.name);
                    const auto* b = sides->theirs.find(chosen.name);
                    if (a == nullptr || b == nullptr || (a->version == b->version && a->commit == b->commit)) {
                        continue;
                    }
                    const auto same = [&](const LockedPackage* p) {
                        return p->version == chosen.version && p->commit == chosen.commit;
                    };
                    if (same(a)) {
                        term::status("Merged", "{} {} from ours (theirs had {})", chosen.name, locked_text(*a),
                                     locked_text(*b));
                    } else if (same(b)) {
                        term::status("Merged", "{} {} from theirs (ours had {})", chosen.name, locked_text(*b),
                                     locked_text(*a));
                    } else {
                        term::status("Merged", "{} {} (ours had {}, theirs {})", chosen.name, locked_text(chosen),
                                     locked_text(*a), locked_text(*b));
                    }
                }
                term::status("Finished", "resolved the merge conflicts in `{}`", file.string());
            } else {
                term::status("Finished", "`{}` is up to date", file.string());
            }
            return 0;
        });
    });
}

// --- search / info / outdated ----------------------------------

/// The registry `search` and `info` use: `--registry`, else the default one.
Result<registry::Index> chosen_index(const Matches& m) {
    const auto name = m.value("registry");
    if (http::offline()) {
        term::note("offline: showing what the cached index files say");
    }
    return registry::registry_url(name).and_then(
        [&](const std::string& url) { return discover::open_index(url, name); });
}

Result<int> cmd_search(const Matches& m) {
    const auto query = *m.positional(0);
    return positive_number(m, "limit", 20).and_then([&](std::size_t limit) {
        return chosen_index(m)
            .and_then([&](registry::Index index) { return registry::search(index, query, limit); })
            .transform([&](const std::vector<registry::SearchEntry>& found) {
                if (messages::json_mode()) {
                    for (const auto& e : found) {
                        auto message = messages::message("search-result");
                        message.set("name", e.name);
                        message.set("version", e.version);
                        message.set("description", e.description);
                        messages::emit(message);
                    }
                    return 0;
                }
                if (found.empty()) {
                    term::note(std::format("no packages match `{}`", query));
                    return 0;
                }
                std::print("{}", discover::format_search(found, m.value("registry")));
                if (found.size() == limit) {
                    term::note(std::format("showing the first {} matches; see more with `--limit`", limit));
                }
                return 0;
            });
    });
}

/**
 * @brief `cx info NAME --usage`: the package's usage notes for coding agents, on stdout.
 *
 * The archive is downloaded (or taken from the cache) and the notes read from it: the file
 * `package.usage` names, else the `## Usage` section of its README.
 *
 * @param index The registry
 * @param name The package
 * @param version The version to show
 * @return 0, also when the package has no notes (a warning says so)
 */
Result<int> print_usage(registry::Index& index, const std::string& name, const registry::IndexVersion& version) {
    return index.fetch(name, version).and_then([&](const path& dir) -> Result<int> {
        // A plain CMake package has no cx.toml, but may have a README.
        std::optional<std::string> declared;
        if (fs::is_regular_file(dir / kManifestName)) {
            auto manifest = load_manifest(dir);
            if (!manifest) {
                return forward_error(manifest);
            }
            declared = manifest->usage;
        }
        auto notes = discover::usage_notes(dir, declared);
        if (!notes) {
            return forward_error(notes);
        }
        if (messages::json_mode()) {
            auto msg = messages::message("usage");
            msg.set("name", name);
            msg.set("version", version.version.to_string());
            msg.set("text", *notes ? json::Value{**notes} : json::Value{});
            messages::emit(msg);
        } else if (*notes) {
            std::print("{}{}", **notes, (*notes)->ends_with('\n') ? "" : "\n");
        }
        if (!*notes) {
            term::warn(std::format("`{}` {} has no usage notes: no `package.usage` file and no `## Usage` section in "
                                   "its README",
                                   name, version.version.to_string()));
        }
        return 0;
    });
}

Result<int> cmd_info(const Matches& m) {
    const auto spec = *m.positional(0);
    const auto at = spec.find('@');
    const auto name = spec.substr(0, at);
    const auto requirement = at == std::string::npos ? std::nullopt : std::optional{spec.substr(at + 1)};
    if (!is_valid_package_name(name)) {
        return fail("invalid package name `{}`; give it as `NAME` or `NAME@VERSION`", name);
    }
    return chosen_index(m).and_then([&](registry::Index index) {
        return index.versions(name).and_then([&](const std::vector<registry::IndexVersion>* versions) {
            if (versions->empty()) {
                return Result<int>{
                    fail("`{}` is not in the registry at `{}`; try `cx search {}`", name, index.url(), name)};
            }
            if (m.flag("usage")) {
                return discover::pick_version(name, *versions, requirement)
                    .and_then([&](const registry::IndexVersion* shown) { return print_usage(index, name, *shown); });
            }
            return discover::pick_version(name, *versions, requirement)
                .transform([&](const registry::IndexVersion* shown) {
                    auto source = index.archive_url(name, *shown);
                    if (source.find("://") == std::string::npos) {
                        source = index.url() + (index.url().ends_with('/') ? "" : "/") + source;
                    }
                    if (messages::json_mode()) {
                        messages::emit(discover::info_message(name, *versions, *shown, source, index.url()));
                    } else {
                        std::print("{}", discover::format_info(name, *versions, *shown, source, index.url(),
                                                               m.value("registry")));
                    }
                    return 0;
                });
        });
    });
}

Result<int> cmd_outdated(const Matches& m) {
    return positive_number(m, "depth", 1).and_then([&](std::size_t depth) {
        return load_context(m).and_then([&](const Context& ctx) -> Result<int> {
            discover::OutdatedOptions options{.depth = static_cast<unsigned>(std::min<std::size_t>(depth, 100))};
            ctx.adjust(options.resolve);
            if (http::offline()) {
                term::note("offline: `Latest` and `Compatible` come from the cached index files");
            }
            return discover::outdated(ctx.root, ctx.packages(), options)
                .transform([&](const std::vector<discover::OutdatedRow>& rows) {
                    std::vector<discover::OutdatedRow> shown;
                    std::ranges::copy_if(rows, std::back_inserter(shown),
                                         [](const discover::OutdatedRow& r) { return r.outdated(); });
                    if (messages::json_mode()) {
                        for (const auto& row : rows) {
                            messages::emit(discover::outdated_message(row));
                        }
                    } else if (shown.empty()) {
                        term::status("Finished", "{} registry dependencies, all up to date", rows.size());
                    } else {
                        std::print("{}", discover::format_outdated(shown));
                    }
                    return 0;
                });
        });
    });
}

/**
 * @brief `cx upgrade`: raises registry requirements in cx.toml, then resolves again.
 *
 * Every cx.toml it changes is restored byte for byte when resolving fails, as with `cx add`.
 */
Result<int> cmd_upgrade(const Matches& m) {
    if (m.flag("locked")) {
        return fail_kind(ErrorKind::Usage, "`cx upgrade` exists to change cx.toml and cx.lock, so it can't run with "
                                           "`--locked`; use `cx outdated` to see what it would change");
    }
    const upgrade::Options options{.names = m.trailing(), .incompatible = m.flag("incompatible")};
    const bool dry_run = m.flag("dry-run");
    return load_context(m).and_then([&](const Context& ctx) -> Result<int> {
        // What the members (or the package) declare, and the workspace's own [workspace.dependencies].
        std::vector<upgrade::Declaration> declared;
        std::vector<std::string> git;
        std::set<std::string> inherited;
        for (const auto* package : ctx.packages()) {
            const auto member = ctx.is_workspace() ? package->name : std::string{};
            auto own = upgrade::declarations(*package, member);
            std::erase_if(own, [](const upgrade::Declaration& d) { return d.section == "workspace.dependencies"; });
            declared.insert(declared.end(), own.begin(), own.end());
            for (const auto* deps :
                 {&package->dependencies, &package->dev_dependencies, &package->build_dependencies}) {
                for (const auto& dep : *deps) {
                    if (dep.inherited) {
                        inherited.insert(dep.name);
                    } else if (dep.kind == Dependency::Kind::Git) {
                        git.push_back(dep.name);
                    }
                }
            }
        }
        if (ctx.is_workspace()) {
            for (auto& d : upgrade::declarations(ctx.project.workspace->manifest, "")) {
                // With -p, only what the member uses.
                if (d.section == "workspace.dependencies" && (!ctx.member || inherited.contains(d.name))) {
                    declared.push_back(std::move(d));
                }
            }
        }
        for (const auto& name : options.names) {
            if (std::ranges::contains(git, name)) {
                term::note(std::format("`{}` is a git dependency: change its `tag` or `rev` in cx.toml instead", name));
            } else if (!std::ranges::contains(declared, name, &upgrade::Declaration::name)) {
                return fail("`{}` is not a registry dependency of {}", name,
                            ctx.is_workspace() ? std::string{"the workspace"} : "`" + ctx.root.name + "`");
            }
        }
        if (options.names.empty() && !git.empty()) {
            std::ranges::sort(git);
            git.erase(std::ranges::unique(git).begin(), git.end());
            std::string names;
            for (const auto& name : git) {
                names += (names.empty() ? "`" : ", `") + name + "`";
            }
            term::note(
                std::format("git dependencies aren't upgraded ({}): change their `tag` or `rev` in cx.toml", names));
        }
        discover::OutdatedOptions outdated{.depth = 1};
        ctx.adjust(outdated.resolve);
        auto rows = discover::outdated(ctx.root, ctx.packages(), outdated);
        if (!rows) {
            return forward_error(rows);
        }
        auto plan = upgrade::plan(declared, *rows, options);
        if (!plan) {
            return forward_error(plan);
        }
        const auto where = [&](const upgrade::Declaration& d) {
            return d.member.empty() ? std::string{} : std::format(" ({})", d.member);
        };
        for (const auto& change : plan->changes) {
            const auto& d = change.declaration;
            term::status("Upgrading", "{} {} -> {}{}", d.name, d.requirement, change.requirement, where(d));
        }
        if (!plan->held_back.empty()) {
            std::string list;
            for (const auto& change : plan->held_back) {
                list += std::format("{}{} {} -> {}", list.empty() ? "" : ", ", change.declaration.name,
                                    change.declaration.requirement, change.requirement);
            }
            term::status("Note", "{} incompatible upgrade{} not applied ({}); use --incompatible",
                         plan->held_back.size(), plan->held_back.size() == 1 ? "" : "s", list);
        }
        if (plan->changes.empty()) {
            term::status("Finished", "every requirement already allows the newest {}release",
                         options.incompatible ? "" : "compatible ");
            return 0;
        }
        if (dry_run) {
            term::note("`--dry-run`: cx.toml and cx.lock were not changed");
            return 0;
        }
        // Edit each file once, keeping the originals to put back.
        std::map<path, std::string> originals;
        std::map<path, std::string> edited;
        std::vector<std::string> names;
        for (const auto& change : plan->changes) {
            const auto& d = change.declaration;
            if (!edited.contains(d.manifest)) {
                auto text = fs::read_file(d.manifest);
                if (!text) {
                    return forward_error(text);
                }
                originals.emplace(d.manifest, *text);
                edited.emplace(d.manifest, std::move(*text));
            }
            auto updated = set_dependency_requirement(edited[d.manifest], d.section, d.name, change.requirement);
            if (!updated) {
                return forward_error(updated);
            }
            edited[d.manifest] = std::move(*updated);
            names.push_back(d.name);
        }
        const auto restore = [&] {
            for (const auto& [file, text] : originals) {
                (void)fs::write_file(file, text);
            }
        };
        for (const auto& [file, text] : edited) {
            if (auto written = fs::write_file(file, text); !written) {
                restore();
                return forward_error(written);
            }
        }
        ResolveOptions again;
        again.update_packages = names;
        auto resolved = load_project().and_then([&](const Project& project) {
            return resolve(project.workspace ? workspace_root_manifest(*project.workspace, {}) : *project.package,
                           again);
        });
        if (!resolved) {
            restore();
            term::note("the upgraded requirements don't resolve, so cx.toml was left as it was");
            return forward_error(resolved);
        }
        return 0;
    });
}

// --- tree / generate ------------------------------------------------------

Result<int> cmd_tree(const Matches& m) {
    std::optional<std::size_t> depth;
    if (m.value("depth")) {
        auto n = positive_number(m, "depth", 1);
        if (!n) {
            return forward_error(n);
        }
        depth = *n;
    }
    const auto edges = m.value("edges");
    if (edges && *edges != "features") {
        return fail("unknown `--edges {}`: the only kind is `features`", *edges);
    }
    return load_context(m).and_then([&](const Context& ctx) {
        auto options = resolve_options(m);
        ctx.adjust(options);
        return resolve(ctx.root, options).and_then([&](const Resolution& res) -> Result<int> {
            if (messages::json_mode()) {
                messages::emit(messages::resolved(res));
                return 0;
            }
            tree::TreeOptions shown{.depth = depth, .features = edges.has_value()};
            if (ctx.is_workspace()) {
                for (const auto* p : ctx.packages()) {
                    shown.roots.push_back(p->name);
                }
            }
            if (const auto inverted = m.value("invert")) {
                return tree::format_inverted(res, *inverted, shown).transform([](const std::string& text) {
                    std::print("{}", text);
                    return 0;
                });
            }
            std::print("{}", tree::format_tree(res, shown));
            return 0;
        });
    });
}

/// The warning flags `cx why --flag` shows: those of the compiler family a path names, else GCC's and Clang's.
std::vector<lints::Compiler> lint_compilers(const std::optional<path>& cxx) {
    const auto name = cxx ? cxx->stem().string() : std::string{};
    if (name.contains("clang")) {
        return {lints::Compiler::Clang};
    }
    if (name.contains("g++") || name.contains("gcc")) {
        return {lints::Compiler::Gcc};
    }
    if (name == "cl") {
        return {lints::Compiler::Msvc};
    }
    return {lints::Compiler::Gcc, lints::Compiler::Clang};
}

/// `cx why --define/--flag/--toolchain/--source`: what in the settings puts it into the build.
Result<int> why_setting(const Matches& m, const Context& ctx) {
    auto options = resolve_options(m);
    ctx.adjust(options);
    return build_options(m).and_then([&](const BuildOptions& build) -> Result<int> {
        auto profile = resolve_profile(ctx.root, build.profile);
        if (!profile) {
            return forward_error(profile);
        }
        auto toolchain = resolve_toolchain(ctx.root, config::current(), build.platform, compilers::Fetch::Ignore);
        if (!toolchain) {
            return forward_error(toolchain);
        }
        const auto emit = [&](std::string_view kind, std::string_view query,
                              const std::vector<why_settings::Explanation>& found, const json::Value& extra) {
            if (messages::json_mode()) {
                auto msg = messages::message("why-setting");
                msg.set("kind", kind);
                msg.set("query", query);
                msg.set("profile", profile->name);
                if (const auto* fields = extra.as_object()) {
                    for (const auto& [key, value] : *fields) {
                        msg.set(key, value);
                    }
                }
                msg.set("settings", why_settings::to_json(found));
                messages::emit(msg);
            } else {
                std::print("{}", why_settings::format(found));
            }
            return 0;
        };
        if (m.flag("toolchain")) {
            return emit("toolchain", "", why_settings::explain_toolchain(ctx.root, config::current(), *toolchain),
                        json::Value{});
        }
        return resolve(ctx.root, options).and_then([&](Resolution res) -> Result<int> {
            if (auto applied = apply_profile_standard(res, *profile); !applied) {
                return forward_error(applied);
            }
            // What the build scripts reported when they last ran, so `cx why` can name them.
            build_script::apply_stored(res, toolchain->output_dir(ctx.root.target_dir(), profile->name));
            auto layouts = build_model::scan_layouts(res);
            if (!layouts) {
                return forward_error(layouts);
            }
            const why_settings::Context context{.resolution = res,
                                                .layouts = *layouts,
                                                .profile = *profile,
                                                .compilers = lint_compilers(toolchain->cxx),
                                                .deny_warnings_flag = build.deny_warnings};
            if (const auto file = m.value("source")) {
                // The directory as the packages' roots are spelled, see find_project().
                auto absolute = fs::current_path().and_then(fs::weakly_canonical).transform([&](const path& cwd) {
                    return cwd / *file;
                });
                if (!absolute) {
                    return forward_error(absolute);
                }
                const auto build_dir = toolchain->output_dir(ctx.root.target_dir(), profile->name);
                std::optional<path> commands = newest_build_tree(build_dir) / "compile_commands.json";
                return why_settings::explain_source(context, path{std::filesystem::path(*absolute).lexically_normal()},
                                                    commands)
                    .transform([&](const why_settings::SourceAnswer& answer) {
                        if (messages::json_mode()) {
                            json::Value extra = json::Object{};
                            extra.set("target", answer.target);
                            extra.set("package", answer.package);
                            extra.set("command", answer.command.empty() ? json::Value{} : json::Value{answer.command});
                            return emit("source", *file, answer.settings, extra);
                        }
                        std::println("{}", term::paint(*file, term::Style::Header, term::Stream::Out));
                        std::println("  compiled by {}\n", answer.target);
                        std::print("{}", why_settings::format(answer.settings));
                        if (!answer.command.empty()) {
                            const auto shown = fs::relative(*commands, ctx.root.root).value_or(*commands);
                            std::println("\ncommand ({}):\n  {}", shown.generic_string(), answer.command);
                        } else {
                            std::println("\n(no compile_commands.json for profile `{}` yet: build it to see the "
                                         "final command line, which also has the flags CMake adds itself)",
                                         profile->name);
                        }
                        return 0;
                    });
            }
            const bool define = m.value("define").has_value();
            const auto query = define ? *m.value("define") : *m.value("flag");
            std::vector<why_settings::Explanation> found;
            for (auto&& e : define ? why_settings::all_defines(context) : why_settings::all_flags(context)) {
                if (why_settings::matches(e.subject, query, define)) {
                    found.push_back(std::move(e));
                }
            }
            if (found.empty()) {
                return fail("no setting of this build (profile `{}`) adds the {} `{}`; cx only knows what it adds "
                            "itself, so for {} that CMake, the compiler or a `build.cmake` add, build and look at "
                            "`compile_commands.json` (`cx why --source <FILE>` shows a file's command line)",
                            profile->name, define ? "define" : "flag", query, define ? "defines" : "flags");
            }
            return emit(define ? "define" : "flag", query, found, json::Value{});
        });
    });
}

Result<int> cmd_why(const Matches& m) {
    const int modes = int{m.positional(0).has_value()} + int{m.value("define").has_value()} +
                      int{m.value("flag").has_value()} + int{m.flag("toolchain")} + int{m.value("source").has_value()};
    if (modes == 0) {
        return fail_kind(ErrorKind::Usage, "say what to explain: a package (`cx why fmt`, `cx why fmt[color]`), or "
                                           "`--define NAME`, `--flag FLAG`, `--toolchain` or `--source FILE`");
    }
    if (modes > 1) {
        return fail_kind(ErrorKind::Usage, "`cx why` explains one thing at a time: give a package, or one of "
                                           "`--define`, `--flag`, `--toolchain` and `--source`");
    }
    return load_context(m).and_then([&](const Context& ctx) -> Result<int> {
        if (!m.positional(0)) {
            return why_setting(m, ctx);
        }
        auto options = resolve_options(m);
        ctx.adjust(options);
        return resolve(ctx.root, options).and_then([&](const Resolution& res) {
            return tree::why(res, *m.positional(0)).transform([](const std::string& text) {
                std::print("{}", text);
                return 0;
            });
        });
    });
}

Result<int> cmd_generate(const Matches& m) {
    return load_context(m)
        .and_then([&](const Context& ctx) {
            auto options = resolve_options(m);
            ctx.adjust(options);
            return resolve(ctx.root, options);
        })
        .and_then([&](Resolution resolution) -> Result<path> {
            // The build scripts run as for a debug build, so the project has their sources and settings.
            auto applied =
                resolve_profile(resolution.root, "debug").and_then([&](const Profile& debug) {
                    return apply_profile_standard(resolution, debug);
                });
            if (!applied) {
                return forward_error(applied);
            }
            auto toolchain = resolve_toolchain(resolution.root, config::current(), std::nullopt);
            if (!toolchain) {
                return forward_error(toolchain);
            }
            const auto output_dir = toolchain->output_dir(resolution.root.target_dir(), "debug");
            return build_script::run(resolution,
                                     {.profile = "debug", .output_dir = output_dir, .toolchain = *toolchain})
                .and_then([&](std::size_t) { return generate(resolution); });
        })
        .transform([](const path& dir) {
            if (messages::json_mode()) {
                auto msg = messages::message("generated");
                msg.set("path", (dir / "CMakeLists.txt").generic_string());
                messages::emit(msg);
            } else {
                std::println("{}", (dir / "CMakeLists.txt").string());
            }
            return 0;
        });
}

json::Value targets_json(const PackageLayout& layout) {
    json::Array out;
    if (layout.has_library()) {
        json::Array sources;
        for (const auto& src : layout.library_sources) {
            sources.emplace_back(src.generic_string());
        }
        json::Value lib = json::Object{};
        lib.set("kind", "lib");
        lib.set("sources", std::move(sources));
        out.push_back(std::move(lib));
    }
    for (const auto& t : layout.targets) {
        json::Array sources;
        for (const auto& src : t.sources) {
            sources.emplace_back(src.generic_string());
        }
        json::Value target = json::Object{};
        target.set("kind", t.kind == Target::Kind::Bin ? std::string_view{"bin"} : to_string(t.kind));
        target.set("name", t.name);
        target.set("sources", std::move(sources));
        target.set("required_features", json::strings(t.required_features));
        out.push_back(std::move(target));
    }
    return out;
}

/// `[{"name": "...", "email": "..."}]`, each key only when it is set.
json::Value authors_json(const std::vector<Author>& authors) {
    json::Array out;
    for (const auto& author : authors) {
        json::Value entry = json::Object{};
        if (author.name) {
            entry.set("name", *author.name);
        }
        if (author.email) {
            entry.set("email", *author.email);
        }
        out.push_back(std::move(entry));
    }
    return out;
}

/// `cx cmake-provider`: resolves and fetches the dependencies, writes their CMake and
/// `provider.cmake` into `target/cx/provider/`, and prints that file's path.
Result<int> cmd_cmake_provider(const Matches& m) {
    return load_context(m).and_then([&](const Context& ctx) -> Result<int> {
        if (ctx.is_workspace()) {
            return fail("`cx cmake-provider` works on one package with its own CMakeLists.txt, not on a workspace");
        }
        auto options = resolve_options(m);
        // What `provider.cmake` passes when it runs cx again (`--locked` comes from CX_PROVIDER_LOCKED).
        std::vector<std::string> arguments;
        for (const auto& feature : m.values("features")) {
            arguments.insert(arguments.end(), {"--features", feature});
        }
        if (m.flag("no-default-features")) {
            arguments.emplace_back("--no-default-features");
        }
        if (m.flag("all-features")) {
            arguments.emplace_back("--all-features");
        }
        auto toolchain = resolve_toolchain(ctx.root, config::current(), std::nullopt, compilers::Fetch::Ignore);
        if (!toolchain) {
            return forward_error(toolchain);
        }
        return resolve(ctx.root, options)
            .and_then([&](const Resolution& res) { return cmake_provider::write(res, *toolchain, arguments); })
            .transform([&](const path& file) {
                term::status("Generated", "the dependencies' CMake in `{}`", file.parent_path().string());
                if (messages::json_mode()) {
                    auto msg = messages::message("generated");
                    msg.set("path", file.generic_string());
                    messages::emit(msg);
                } else {
                    std::println("{}", file.string());
                }
                return 0;
            });
    });
}

/// `[package.metadata]` or `[workspace.metadata]` as JSON: an object, or null.
json::Value metadata_json(const std::optional<toml::Table>& metadata) {
    return metadata ? json::from_toml(*metadata) : json::Value{};
}

/// `cx metadata`: the resolved graph, targets and build paths as one JSON document.
Result<int> cmd_metadata(const Matches& m) {
    return load_context(m).and_then([&](const Context& ctx) {
        auto options = resolve_options(m);
        ctx.adjust(options);
        return build_options(m)
            .and_then([&](const BuildOptions& build) { return resolve_profile(ctx.root, build.profile); })
            .and_then([&](const Profile& profile) {
                return resolve(ctx.root, options).and_then([&](Resolution res) -> Result<int> {
                    // The members' standard is the profile's, as a build would use it.
                    if (auto applied = apply_profile_standard(res, profile); !applied) {
                        return forward_error(applied);
                    }
                    const auto set_language = [](json::Value& entry, const Manifest& manifest) {
                        entry.set("language", manifest.language == Language::Cxx ? "c++" : "c");
                        entry.set("standard", manifest.standard);
                        entry.set("interface_standard", manifest.public_standard());
                        entry.set("c_standard",
                                  manifest.c_standard ? json::Value{*manifest.c_standard} : json::Value{});
                    };
                    json::Array packages;
                    std::vector<std::string> members = ctx.root.workspace_members;
                    if (!ctx.is_workspace()) {
                        // The root package is not part of `res.packages`.
                        auto layout = scan_layout(ctx.root);
                        if (!layout) {
                            return forward_error(layout);
                        }
                        json::Value root = json::Object{};
                        root.set("name", ctx.root.name);
                        root.set("version", ctx.root.version);
                        root.set("authors", authors_json(ctx.root.authors));
                        root.set("source", "path+.");
                        root.set("kind", "cx");
                        root.set("source_dir", ctx.root.root.generic_string());
                        root.set("features", json::strings(res.root_features));
                        root.set("dependencies", json::strings(res.root_dependencies));
                        root.set("dev_dependencies", json::strings(res.root_dev_dependencies));
                        root.set("targets", targets_json(*layout));
                        root.set("metadata", metadata_json(ctx.root.metadata));
                        set_language(root, res.root);
                        packages.push_back(std::move(root));
                        members = {ctx.root.name};
                    }
                    for (const auto& pkg : res.packages) {
                        auto entry = messages::package(pkg, res);
                        if (pkg.kind == ResolvedPackage::Kind::Native && pkg.manifest) {
                            auto layout = scan_layout(*pkg.manifest);
                            if (!layout) {
                                return forward_error(layout);
                            }
                            entry.set("targets", targets_json(*layout));
                            entry.set("authors", authors_json(pkg.manifest->authors));
                            entry.set("metadata", metadata_json(pkg.manifest->metadata));
                            set_language(entry, *pkg.manifest);
                        }
                        packages.push_back(std::move(entry));
                    }
                    // Never downloads a compiler: metadata only describes the project.
                    auto toolchain =
                        resolve_toolchain(ctx.root, config::current(), m.value("target"), compilers::Fetch::Ignore);
                    if (!toolchain) {
                        return forward_error(toolchain);
                    }
                    const auto output_dir = toolchain->output_dir(ctx.root.target_dir(), profile.name);
                    json::Value doc = json::Object{};
                    doc.set("format_version", messages::kFormatVersion);
                    doc.set("workspace_root", ctx.root.root.generic_string());
                    doc.set("target_directory", ctx.root.target_dir().generic_string());
                    doc.set("profile", profile.name);
                    doc.set("output_directory", output_dir.generic_string());
                    const auto build_dir = newest_build_tree(output_dir);
                    doc.set("build_directory", build_dir.generic_string());
                    doc.set("compile_commands", (build_dir / "compile_commands.json").generic_string());
                    doc.set("members", json::strings(members));
                    doc.set("packages", std::move(packages));
                    // The workspace's own tables, for tools that read them.
                    std::optional<toml::Table> workspace_metadata;
                    if (ctx.is_workspace() && ctx.project.workspace->manifest.workspace) {
                        workspace_metadata = ctx.project.workspace->manifest.workspace->metadata;
                    }
                    doc.set("workspace_metadata", metadata_json(workspace_metadata));
                    std::println("{}", doc.dump());
                    return 0;
                });
            });
    });
}

// --- index signing -----------------------------------------------------------

Result<signing::SecretKey> read_secret_key(const std::string& file) {
    return fs::read_file(file)
        .and_then([](const std::string& text) { return signing::parse_secret_key(text); })
        .transform_error(context(std::format("could not read the signing key `{}`", file)));
}

/// Writes `<file>.sig` next to an index file.
Result<void> sign_file(const path& file, const signing::SecretKey& key) {
    return fs::read_file(file).and_then([&](const std::string& text) {
        return fs::write_file(file.string() + ".sig", signing::sign(text, key));
    });
}

/// The index files of a static index: config.toml and the package files, but not the list of them (files.toml).
Result<std::vector<path>> index_files(const path& dir) {
    if (!fs::is_regular_file(dir / "config.toml")) {
        return fail("`{}` is not a cx registry index (it has no config.toml)", dir.string());
    }
    std::vector<path> out;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it{dir, ec};
    for (; !ec && it != std::filesystem::recursive_directory_iterator{}; it.increment(ec)) {
        const auto name = it->path().filename().string();
        // `target/` has the logs of `cx index check --jobs`.
        if (it->is_directory(ec) && (name.starts_with('.') || it->path() == dir / "target")) {
            it.disable_recursion_pending();
            continue;
        }
        const auto ext = it->path().extension().string();
        if (it->is_regular_file(ec) && !name.starts_with('.') && ext != ".sig" && ext != ".gz" && ext != ".tgz" &&
            ext != ".meta" && it->path() != dir / registry::kFileList) {
            out.push_back(it->path());
        }
    }
    if (ec) {
        return fail("could not list `{}`: {}", dir.string(), ec.message());
    }
    std::ranges::sort(out);
    return out;
}

/**
 * @brief Signs every file of a static index, and the list of them.
 *
 * @param dir The index directory
 * @param key The secret key
 * @param validity How long the list is valid, in seconds (0: forever); none: as long as the list it replaces
 * @return How many files were signed
 */
Result<std::size_t> sign_index(const path& dir, const signing::SecretKey& key, std::optional<std::int64_t> validity) {
    return index_files(dir).and_then([&](const std::vector<path>& files) -> Result<std::size_t> {
        std::vector<std::string> names;
        for (const auto& file : files) {
            if (auto signed_ = sign_file(file, key); !signed_) {
                return forward_error(signed_);
            }
            names.push_back(file.lexically_relative(dir).generic_string());
        }
        registry::LocalStorage storage{dir};
        if (!validity) {
            // A list of another key says nothing about this one.
            const auto old = registry::load_file_list(storage, key);
            if (old && *old && (*old)->expires) {
                validity = *(*old)->expires - (*old)->created;
            }
        }
        if (validity && *validity <= 0) {
            validity.reset();
        }
        return registry::write_file_list(storage, names, key, time::system_now(), validity).transform([&] {
            return files.size();
        });
    });
}

/// Signs files of a static index that changed, and brings its list up to date.
Result<void> sign_changed(const path& dir, const std::vector<std::string>& files, const signing::SecretKey& key) {
    for (const auto& file : files) {
        if (auto signed_ = sign_file(dir / file, key); !signed_) {
            return signed_;
        }
    }
    registry::LocalStorage storage{dir};
    return registry::update_file_list(storage, files, key, time::system_now());
}

/// `--index <DIR>`, else the current directory; it must be an index.
Result<path> index_dir(const Matches& m) {
    const path dir{m.value("index").value_or(".")};
    if (!fs::is_regular_file(dir / "config.toml")) {
        return fail("`{}` is not a cx registry index (it has no config.toml); name the index directory with `--index`, "
                    "or start one with `cx index init`",
                    dir.string());
    }
    return dir;
}

/// `cx index import vcpkg|conan <DIR> <NAME>...`
Result<int> index_import(const Matches& m) {
    const auto kind = *m.positional(0);
    const path from{*m.positional(1)};
    const auto version = m.value("version");
    if (kind != "vcpkg" && kind != "conan") {
        return fail_kind(ErrorKind::Usage, "cx can't import from `{}`; use `vcpkg` or `conan`", kind);
    }
    if (m.trailing().empty()) {
        return fail_kind(ErrorKind::Usage, "name the {} to import: `cx index import {} {} <NAME>...`",
                         kind == "vcpkg" ? "ports" : "recipes", kind, from.string());
    }
    if (version && (kind == "vcpkg" || m.trailing().size() != 1)) {
        return fail_kind(ErrorKind::Usage, "{}",
                         kind == "vcpkg" ? "a vcpkg port has one version, so `--version` doesn't apply; check out the "
                                           "vcpkg commit with the version you want"
                                         : "`--version` needs exactly one recipe");
    }
    return index_dir(m).and_then([&](const path& index) -> Result<int> {
        const auto requested = m.trailing();
        const auto read = [&](const std::string& name) {
            // `--version` is the named recipe's, not that of what it depends on.
            return kind == "vcpkg" ? registry::from_vcpkg_port(from, name)
                                   : registry::from_conan_recipe(
                                         from, name, name == requested.front() ? version : std::nullopt);
        };
        const auto missing = registry::missing_dependencies(requested, read, [&](const std::string& name) {
            return fs::exists(index / registry::index_path(name));
        });
        auto names = requested;
        if (m.flag("with-dependencies")) {
            // Those that others need first, also among the named ones.
            names = missing;
            for (const auto& name : requested) {
                if (!std::ranges::contains(names, name)) {
                    names.push_back(name);
                }
            }
        }
        std::size_t failed = 0;
        for (const auto& name : names) {
            auto done = read(name).and_then([&](const registry::Recipe& recipe) {
                return index_tools::import(index, recipe, m.flag("dry-run"));
            });
            if (done) {
                continue;
            }
            if (names.size() == 1) {
                return forward_error(done);
            }
            term::warn(std::format("`{}` was not imported: {}", name, done.error().message()));
            ++failed;
        }
        std::string list;
        for (const auto& name : missing) {
            if (!std::ranges::contains(names, name)) {
                list += " " + name;
            }
        }
        if (!list.empty()) {
            term::note(std::format("the index lacks dependencies of these packages; import them in this order, or use "
                                   "`--with-dependencies`:{}",
                                   list));
        }
        if (failed > 0) {
            return fail("{} of {} packages could not be imported", failed, names.size());
        }
        return 0;
    });
}

/// `cx index check --pending`: what a cx-registry has no results for.
Result<int> index_check_pending(const Matches& m) {
    if (!m.trailing().empty() || m.value("index") || m.value("header") || m.flag("record") ||
        m.value("changed-since") || m.flag("all") || m.flag("dependents") || m.value("shard") ||
        m.flag("feature-sets") || m.flag("link-all") || m.flag("resume") || m.value("jobs")) {
        return fail_kind(ErrorKind::Usage,
                         "`--pending` takes its packages from the registry, so it only goes with `--registry`, "
                         "`--every`, `--profile`, `--target`, `--isolated` and `--image`");
    }
    const auto targets = m.values("target");
    if (targets.size() > 1) {
        return fail_kind(ErrorKind::Usage, "`--pending` checks one target; run one cx per target");
    }
    index_tools::WorkerOptions options{.registry = m.value("registry"),
                                       .target = targets.empty() ? std::nullopt : std::optional{targets.front()},
                                       .isolated = m.flag("isolated"),
                                       .image = m.value("image")};
    if (const auto profiles = m.values("profile"); !profiles.empty()) {
        options.profiles = profiles;
    }
    if (const auto every = m.value("every")) {
        auto seconds = time::parse_duration(*every);
        if (!seconds || *seconds < 1) {
            return fail_kind(ErrorKind::Usage, "`--every` needs a time such as `5m`, not `{}`", *every);
        }
        options.every = *seconds;
    }
    return index_tools::check_pending(options).transform([](std::size_t count) {
        term::status("Finished", "{} version{} checked", count, count == 1 ? "" : "s");
        return 0;
    });
}

/// A whole number from 1.
std::optional<std::size_t> parse_count(std::string_view text) {
    std::size_t out = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc{} && end == text.data() + text.size() && out > 0 ? std::optional{out} : std::nullopt;
}

/// `--shard K/N`: K and N, with 1 <= K <= N.
Result<std::pair<std::size_t, std::size_t>> parse_shard(std::string_view text) {
    const auto number = [](std::string_view digits) {
        std::size_t out = 0;
        const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), out);
        return ec == std::errc{} && end == digits.data() + digits.size() ? out : 0;
    };
    const auto slash = text.find('/');
    const auto shard = number(text.substr(0, slash));
    const auto shards = slash == std::string_view::npos ? 0 : number(text.substr(slash + 1));
    if (shard == 0 || shard > shards) {
        return fail_kind(ErrorKind::Usage, "`--shard {}` isn't a part of a whole, such as `2/4`", text);
    }
    return std::pair{shard, shards};
}

/// The versions `--changed-since`, `--dependents` or `--all` stands for.
Result<std::vector<index_tools::Subject>> index_subjects(const Matches& m) {
    const auto targets = m.values("target");
    if (targets.size() > 1) {
        return fail_kind(ErrorKind::Usage, "`--changed-since` and `--all` check one target at a time");
    }
    const auto platform = targets.empty() ? cfg::host() : cfg::from_triple(targets.front());
    return index_dir(m).and_then([&](const path& index) -> Result<std::vector<index_tools::Subject>> {
        if (m.flag("all")) {
            return index_tools::newest_versions(index, platform);
        }
        auto changed = index_tools::changed_versions(index, *m.value("changed-since"), platform);
        return changed && m.flag("dependents") ? index_tools::dependents_of(index, *changed, platform)
                                               : std::move(changed);
    });
}

/// `cx index check <NAME[@VERSION]>...`: the version, else the newest.
Result<int> index_check(const Matches& m) {
    if (m.value("image") && !m.flag("isolated")) {
        return fail_kind(ErrorKind::Usage, "`--image` needs `--isolated`");
    }
    if (m.flag("pending")) {
        return index_check_pending(m);
    }
    if (m.value("registry") || m.value("every")) {
        return fail_kind(ErrorKind::Usage, "`--registry` and `--every` need `--pending`");
    }
    auto specs = m.trailing();
    const auto since = m.value("changed-since");
    const bool all = m.flag("all");
    if ((specs.empty() ? 0 : 1) + (since ? 1 : 0) + (all ? 1 : 0) != 1) {
        return fail_kind(ErrorKind::Usage, "{}",
                         specs.empty() && !since && !all
                             ? "name the packages to check: `cx index check <NAME[@VERSION]>...`, or use "
                               "`--changed-since <REF>` or `--all`"
                             : "names, `--changed-since` and `--all` each say which packages to check; use one of them");
    }
    if (m.flag("dependents") && !since) {
        return fail_kind(ErrorKind::Usage, "`--dependents` needs `--changed-since`");
    }
    auto shard = m.value("shard") ? parse_shard(*m.value("shard")) : std::pair<std::size_t, std::size_t>{1, 1};
    if (!shard) {
        return forward_error(shard);
    }
    if (since || all) {
        auto subjects = index_subjects(m);
        if (!subjects) {
            return forward_error(subjects);
        }
        if (subjects->empty()) {
            term::status("Finished", "{}",
                         all ? std::string{"the index has no version to check"}
                         : m.flag("dependents")
                             ? std::format("nothing depends on what has changed since `{}`", *since)
                             : std::format("no version to check has changed since `{}`", *since));
            return 0;
        }
        for (const auto& subject : *subjects) {
            specs.push_back(std::format("{}@{}", subject.name, subject.version));
        }
    }
    if (shard->second > 1) {
        std::vector<std::string> mine;
        for (std::size_t i = shard->first - 1; i < specs.size(); i += shard->second) {
            mine.push_back(specs[i]);
        }
        specs = std::move(mine);
        if (specs.empty()) {
            term::status("Finished", "shard {}/{} has no version to check", shard->first, shard->second);
            return 0;
        }
    }
    index_tools::BatchOptions batch{.checks = {},
                                    .resume = m.flag("resume"),
                                    .record = m.flag("record"),
                                    .logs = path{"target"} / "index-check"};
    if (const auto jobs = m.value("jobs")) {
        const auto number = parse_count(*jobs);
        if (!number) {
            return fail_kind(ErrorKind::Usage, "`--jobs` needs a number of packages from 1, not `{}`", *jobs);
        }
        batch.jobs = *number;
    }
    // Set by the cx that runs several of these at once.
    std::optional<std::size_t> build_jobs;
    if (const char* share = std::getenv("CX_INDEX_CHECK_BUILD_JOBS"); share != nullptr) {
        build_jobs = parse_count(share);
    }
    return index_dir(m).and_then([&](const path& index) -> Result<int> {
        for (const auto& spec : specs) {
            const auto at = spec.find('@');
            const auto name = spec.substr(0, at);
            index_tools::CheckOptions options{
                .index = index, .name = name, .version = {}, .header = m.value("header"),
                .feature_sets = m.flag("feature-sets"), .link_all = m.flag("link-all"),
                .isolated = m.flag("isolated"), .image = m.value("image"), .build_jobs = build_jobs};
            if (!is_valid_package_name(name)) {
                return fail("invalid package name `{}`: {}", name, package_name_rule(name));
            }
            if (const auto profiles = m.values("profile"); !profiles.empty()) {
                options.profiles = profiles;
            }
            auto version =
                fs::read_file(index / registry::index_path(name))
                    .transform_error([&](const Error&) {
                        return Error{std::format("`{}` is not in the index `{}`", name, index.string())};
                    })
                    .and_then([&](const std::string& text) {
                        return registry::parse_index_file(text, name, (index / registry::index_path(name)).string())
                            .transform(registry::current_revisions);
                    })
                    .and_then([&](const std::vector<registry::IndexVersion>& versions) {
                        return discover::pick_version(name, versions,
                                                      at == std::string::npos ? std::nullopt
                                                                              : std::optional{spec.substr(at + 1)})
                            .transform([](const registry::IndexVersion* v) { return v->version; });
                    });
            if (!version) {
                return forward_error(version);
            }
            options.version = std::move(*version);
            // An empty target is the host.
            auto targets = m.values("target");
            if (targets.empty()) {
                targets.emplace_back();
            }
            for (const auto& target : targets) {
                options.target = target.empty() ? std::nullopt : std::optional{target};
                batch.checks.push_back(options);
            }
        }
        auto result = index_tools::check_all(batch);
        if (!result) {
            return forward_error(result);
        }
        if (batch.checks.size() > 1 || result->skipped > 0) {
            term::status("Finished", "{} passed, {} failed, {} skipped", result->passed, result->failed.size(),
                         result->skipped);
        }
        if (!result->failed.empty()) {
            std::string list;
            for (const auto& item : result->failed) {
                list += (list.empty() ? "" : ", ") + item;
            }
            return fail_kind(ErrorKind::Build, "the check failed for {}", list);
        }
        return 0;
    });
}

/// `cx index lint`
Result<int> index_lint(const Matches& m) {
    return index_dir(m)
        .and_then([&](const path& index) { return index_tools::lint(index, m.value("changed-since")); })
        .and_then([](const std::vector<index_tools::Problem>& problems) -> Result<int> {
            for (const auto& problem : problems) {
                term::warn(std::format("{}: {}", problem.rule, problem.message));
            }
            if (!problems.empty()) {
                return fail("the index has {} problem{}", problems.size(), problems.size() == 1 ? "" : "s");
            }
            term::status("Finished", "the entries follow the rules");
            return 0;
        });
}

/// `cx index archives`
Result<int> index_archives(const Matches& m) {
    const auto out = m.value("out").transform([](const std::string& dir) { return path{dir}; });
    return index_dir(m)
        .and_then([&](const path& index) { return index_tools::archives(index, out); })
        .and_then([](const index_tools::ArchiveReport& report) -> Result<int> {
            for (const auto& problem : report.problems) {
                term::warn(problem);
            }
            if (!report.problems.empty()) {
                return fail("{} of {} archives changed or can't be downloaded", report.problems.size(),
                            report.problems.size() + report.good);
            }
            term::status("Finished", "{} archive{} as the index says", report.good, report.good == 1 ? " is" : "s are");
            return 0;
        });
}

/// `cx index bump <NAME>...`
Result<int> index_bump(const Matches& m) {
    auto names = m.trailing();
    const bool all = m.flag("all");
    if (names.empty() != all || (m.value("version") && names.size() != 1)) {
        return fail_kind(ErrorKind::Usage, "{}",
                         names.empty() && !all
                             ? "name the packages to look for newer releases of: `cx index bump <NAME>...`, or use "
                               "`--all`"
                         : all && !names.empty() ? "`--all` takes every package, so it doesn't go with names"
                                                 : "`--version` needs exactly one package");
    }
    if (all) {
        auto found = index_dir(m).and_then(index_tools::upstream_packages);
        if (!found) {
            return forward_error(found);
        }
        names = std::move(*found);
        if (names.empty()) {
            term::status("Finished", "no package of the index has an upstream `url`");
            return 0;
        }
    }
    return index_dir(m).and_then([&](const path& index) -> Result<int> {
        std::size_t failed = 0;
        std::optional<ErrorKind> kind;
        for (const auto& name : names) {
            if (!is_valid_package_name(name)) {
                return fail("invalid package name `{}`: {}", name, package_name_rule(name));
            }
            auto done = index_tools::bump({.index = index,
                                           .name = name,
                                           .version = m.value("version"),
                                           .check = !m.flag("no-check"),
                                           .dry_run = m.flag("dry-run")});
            if (done) {
                continue;
            }
            if (names.size() == 1) {
                return forward_error(done);
            }
            kind = done.error().kind();
            term::warn(std::format("`{}`: {}", name, done.error().message()));
            ++failed;
        }
        if (failed > 0) {
            return fail_kind(*kind, "{} of {} packages could not be updated", failed, names.size());
        }
        return 0;
    });
}

Result<int> cmd_index(const Matches& m) {
    const auto action = *m.subcommand();
    if (action == "init") {
        const path dir{m.positional(0).value_or(".")};
        return index_tools::init(dir).transform([&] {
            term::status("Created", "an index in `{}`; its README.md says how to publish it", dir.string());
            return 0;
        });
    }
    if (action == "import") {
        return index_import(m);
    }
    if (action == "check") {
        return index_check(m);
    }
    if (action == "lint") {
        return index_lint(m);
    }
    if (action == "revise") {
        const auto spec = *m.positional(0);
        const auto at = spec.find('@');
        return index_dir(m)
            .and_then([&](const path& index) {
                return index_tools::revise(index, spec.substr(0, at),
                                           at == std::string::npos ? std::nullopt : std::optional{spec.substr(at + 1)});
            })
            .transform([](int) { return 0; });
    }
    if (action == "overlay") {
        const auto spec = *m.positional(0);
        const auto at = spec.find('@');
        return index_dir(m)
            .and_then([&](const path& index) {
                return index_tools::overlay(
                    {.index = index,
                     .name = spec.substr(0, at),
                     .version = at == std::string::npos ? std::nullopt : std::optional{spec.substr(at + 1)},
                     .header_only = m.flag("header-only"),
                     .sources = m.values("sources"),
                     .includes = m.values("include"),
                     .subdirectory = m.value("subdirectory"),
                     .threads = m.flag("threads"),
                     .math = m.flag("math"),
                     .since = m.value("changed-since")});
            })
            .transform([] { return 0; });
    }
    if (action == "archives") {
        return index_archives(m);
    }
    if (action == "bump") {
        return index_bump(m);
    }
    if (action == "site") {
        auto base = m.value("url").value_or("");
        while (base.ends_with('/')) {
            base.pop_back();
        }
        auto repository = m.value("repository").value_or("");
        while (repository.ends_with('/')) {
            repository.pop_back();
        }
        if (!repository.empty() && !registry::is_web_link(repository)) {
            return fail("`--repository` takes an address such as `https://github.com/<owner>/<name>`");
        }
        const path out{*m.positional(1)};
        const auto directory = [](const std::string& dir) { return path{dir}; };
        return index_files(*m.positional(0))
            .and_then([&](const std::vector<path>&) {
                return index_tools::site({.index = *m.positional(0),
                                          .out = out,
                                          .base_url = base,
                                          .title = m.value("title").value_or("cx packages"),
                                          .readmes = m.flag("readme"),
                                          .advisories = m.value("advisories").transform(directory),
                                          .intro = m.flag("intro"),
                                          .repository = repository,
                                          .outside = m.value("outside").transform(directory)});
            })
            .transform([&](std::size_t count) {
                term::status("Wrote", "the pages of {} packages to `{}`", count, out.string());
                return 0;
            });
    }
    if (action == "keygen") {
        const auto out = m.value("out");
        if (!out) {
            return fail("usage: `cx index keygen --out <FILE>` (the secret key is written to FILE)");
        }
        if (fs::exists(*out)) {
            return fail("`{}` already exists; cx won't overwrite a key", *out);
        }
        const auto key = signing::generate();
        return config::write_private_file(*out, signing::format_secret_key(key) + "\n").transform([&] {
            term::status("Generated", "a signing key in `{}`; add the public key below to `keys`", *out);
            std::println("{}", signing::format_public_key(signing::public_key(key)));
            return 0;
        });
    }
    if (action == "sign") {
        const auto key_file = m.value("key");
        if (!key_file) {
            return fail("usage: `cx index sign --key <FILE> [DIR | FILE]`");
        }
        const path dir{m.positional(0).value_or(".")};
        std::optional<std::int64_t> validity;
        if (const auto given = m.value("valid-for")) {
            auto parsed = time::parse_duration(*given);
            if (!parsed) {
                return std::unexpected(std::move(parsed).error().with_context("`--valid-for`"));
            }
            validity = *parsed;
        }
        // A single file (such as a release's cx-release.toml) gets its own `.sig`.
        if (fs::is_regular_file(dir)) {
            return read_secret_key(*key_file).and_then([&](const signing::SecretKey& key) {
                return sign_file(dir, key).transform([&] {
                    term::status("Signed", "`{}`", dir.string());
                    return 0;
                });
            });
        }
        return read_secret_key(*key_file).and_then([&](const signing::SecretKey& key) {
            return sign_index(dir, key, validity).transform([&](std::size_t count) {
                term::status("Signed", "{} index files in `{}`", count, dir.string());
                return 0;
            });
        });
    }
    if (action == "search") {
        // The list `cx search` reads from a static registry.
        const path dir{m.positional(0).value_or(".")};
        return index_files(dir)
            .and_then([&](const std::vector<path>&) { return registry::rebuild_search_file(dir); })
            .and_then([&](std::size_t count) -> Result<int> {
                const auto file = dir / registry::kSearchFile;
                if (const auto key_file = m.value("key")) {
                    auto signed_ = read_secret_key(*key_file).and_then([&](const signing::SecretKey& key) {
                        return sign_changed(dir, {std::string{registry::kSearchFile}}, key);
                    });
                    if (!signed_) {
                        return forward_error(signed_);
                    }
                }
                term::status("Wrote", "`{}` with {} packages", file.string(), count);
                return 0;
            });
    }
    if (action == "pubkey") {
        const auto key_file = m.value("key");
        if (!key_file) {
            return fail("usage: `cx index pubkey --key <FILE>`");
        }
        return read_secret_key(*key_file).transform([](const signing::SecretKey& key) {
            std::println("{}", signing::format_public_key(signing::public_key(key)));
            return 0;
        });
    }
    return fail("unknown subcommand `cx index {}`", action);
}

// --- fmt / lint / doc ------------------------------------------------------

/// The packages of the context with their layouts.
Result<std::vector<std::pair<const Manifest*, PackageLayout>>> layouts_of(const Context& ctx) {
    std::vector<std::pair<const Manifest*, PackageLayout>> out;
    for (const auto* manifest : ctx.packages()) {
        auto layout = scan_layout(*manifest);
        if (!layout) {
            return forward_error(layout);
        }
        out.emplace_back(manifest, std::move(*layout));
    }
    return out;
}

/// `cx fmt`/`lint` use the clang-format and clang-tidy of the managed compiler, when there is one.
void prefer_managed_llvm_tools(const Toolchain& toolchain) {
    if (!toolchain.managed || toolchain.managed->family != compilers::Family::Clang) {
        return;
    }
    for (const auto tool : {provision::Tool::ClangFormat, provision::Tool::ClangTidy}) {
        const auto program = compilers::program(*toolchain.managed, provision::name(tool));
        if (fs::exists(program)) {
            provision::prefer(
                tool,
                {.program = program, .version = toolchain.managed->version, .source = provision::Source::Managed});
        }
    }
}

Result<int> cmd_fmt(const Matches& m) {
    const bool check = m.flag("check");
    auto ctx = load_context(m);
    if (!ctx) {
        return forward_error(ctx);
    }
    // Only an installed compiler: formatting never downloads one.
    if (auto toolchain = resolve_toolchain(ctx->root, config::current(), std::nullopt, compilers::Fetch::Ignore)) {
        prefer_managed_llvm_tools(*toolchain);
    }
    return layouts_of(*ctx).and_then([&](const auto& packages) -> Result<int> {
        std::vector<path> files;
        bool project_style = false;
        for (const auto& [manifest, layout] : packages) {
            auto own = tools::package_files(*manifest, layout);
            if (!own) {
                return forward_error(own);
            }
            files.insert(files.end(), own->begin(), own->end());
            project_style = project_style || tools::has_config(manifest->root, ".clang-format") ||
                            tools::has_config(manifest->root, "_clang-format");
        }
        const auto formatted = tools::format(files, check, project_style);
        return formatted.and_then([&](const tools::FormatResult& result) -> Result<int> {
            if (!check) {
                term::status("Formatted", "{} file{}", result.files, result.files == 1 ? "" : "s");
                return 0;
            }
            const auto cwd = fs::current_path();
            for (const auto& file : result.unformatted) {
                const auto shown = cwd ? fs::relative(file, *cwd) : Result<path>{file};
                std::println("{}", shown ? shown->generic_string() : file.generic_string());
            }
            if (!result.unformatted.empty()) {
                return fail("{} of {} files need formatting; run `cx fmt`", result.unformatted.size(), result.files);
            }
            term::status("Checked", "{} file{} formatted", result.files, result.files == 1 ? " is" : "s are");
            return 0;
        });
    });
}

Result<int> cmd_lint(const Matches& m) {
    return load_context(m).and_then([&](const Context& ctx) {
        return context_build_options(m, ctx).and_then([&](BuildOptions options) {
            // A build first: compile_commands.json must exist, and generated headers be current.
            options.build_tests = true;
            options.build_examples = true;
            options.build_benches = true;
            return build(ctx.root, options).and_then([&](const BuildResult& result) -> Result<int> {
                prefer_managed_llvm_tools(result.toolchain);
                const unsigned jobs = options.jobs.value_or(std::max(1U, std::thread::hardware_concurrency()));
                tools::LintResult total;
                for (const auto& p : result.packages) {
                    const auto files = tools::translation_units(p.layout);
                    term::status("Linting", "{} v{} ({} files)", p.manifest.name, p.manifest.version, files.size());
                    auto linted = tools::lint(files, p.manifest.root, result.build_dir, m.flag("fix"), jobs);
                    if (!linted) {
                        return forward_error(linted);
                    }
                    total.warnings += linted->warnings;
                    total.errors += linted->errors;
                }
                if (total.warnings + total.errors > 0) {
                    return fail("clang-tidy reported {} warning{} and {} error{}{}", total.warnings,
                                total.warnings == 1 ? "" : "s", total.errors, total.errors == 1 ? "" : "s",
                                m.flag("fix") ? "" : " (`cx lint --fix` applies the suggested fixes)");
                }
                term::status("Finished", "clang-tidy found nothing");
                return 0;
            });
        });
    });
}

/// `cx check`: syntax-only compiles of the package's own sources.
Result<int> cmd_check(const Matches& m) {
    return load_context(m).and_then([&](const Context& ctx) {
        bool unused_checked = false;
        return for_feature_sets(m, ctx, "check", [&](const Manifest& root, BuildOptions options) {
            options.check_only = true;
            options.check_all_targets = m.flag("all-targets");
            return build(root, options).and_then([&](const BuildResult& result) -> Result<int> {
                if (m.flag("unused-deps") && !std::exchange(unused_checked, true)) {
                    if (auto warned = warn_unused_dependencies(result); !warned) {
                        return forward_error(warned);
                    }
                }
                const unsigned jobs = options.jobs.value_or(std::max(1U, std::thread::hardware_concurrency()));
                std::vector<std::pair<path, std::string>> roots;
                for (const auto& pkg : result.resolution.packages) {
                    if (!pkg.is_external()) {
                        roots.emplace_back(pkg.source_dir, pkg.name);
                    }
                }
                for (const auto& p : result.packages) {
                    roots.emplace_back(p.manifest.root, p.manifest.name);
                }
                // Again: build() gave it back, and the check reads and writes the build tree too.
                auto lock = BuildLock::acquire(root.target_dir());
                if (!lock) {
                    return forward_error(lock);
                }
                std::size_t failed = 0;
                std::size_t checked = 0;
                std::size_t fresh = 0;
                for (const auto& p : result.packages) {
                    auto files = checked_sources(p, m.flag("all-targets"));
                    term::status("Checking", "{} v{} ({} files)", p.manifest.name, p.manifest.version, files.size());
                    BuildOutput output{false, messages::json_mode(), roots};
                    auto summary = check::run({.build_dir = result.build_dir,
                                               .stamp_dir = result.output_dir / "check",
                                               .files = std::move(files),
                                               .jobs = jobs,
                                               .on_output = [&](std::string_view text) { output.feed(text); }});
                    output.finish(summary && summary->failed == 0);
                    if (!summary) {
                        return forward_error(summary);
                    }
                    failed += summary->failed;
                    checked += summary->checked;
                    fresh += summary->fresh;
                }
                if (messages::json_mode()) {
                    auto done = messages::message("build-finished");
                    done.set("success", failed == 0);
                    messages::emit(done);
                }
                if (failed > 0) {
                    return fail_kind(ErrorKind::Build, "{} of {} file{} failed to compile", failed, checked,
                                     checked == 1 ? "" : "s");
                }
                term::status("Finished", "checked {} file{} ({} up to date)", checked, checked == 1 ? "" : "s", fresh);
                return 0;
            });
        });
    });
}

// --- expand / asm / debug --------------------------------------

/// What `cx expand` and `cx asm` work from: the build (configured, generated files current)
/// and the build's compile command for FILE.
struct CompileFor {
    BuildResult result;
    check::CompileCommand command;
};

/// The compile commands of a build tree.
Result<std::vector<check::CompileCommand>> read_compile_commands(const path& build_dir) {
    const auto file = build_dir / "compile_commands.json";
    if (!fs::is_regular_file(file)) {
        return fail("the build has no `{}`, which `cx expand` and `cx asm` read; the Visual Studio generator "
                    "doesn't write one, so install Ninja",
                    file.string());
    }
    return fs::read_file(file).and_then([](const std::string& text) { return check::parse_compile_commands(text); });
}

/// Configures and prepares the build as `cx check` does, then finds FILE's command.
Result<CompileFor> compile_command_for(const Matches& m, const std::string& file) {
    auto cwd = fs::current_path();
    if (!cwd) {
        return forward_error(cwd);
    }
    auto wanted = fs::weakly_canonical(*cwd / file);
    if (!wanted) {
        return forward_error(wanted);
    }
    if (!fs::is_regular_file(*wanted)) {
        return fail("`{}` is not a file", file);
    }
    return load_context(m).and_then([&](const Context& ctx) {
        return context_build_options(m, ctx).and_then([&](BuildOptions options) {
            options.check_only = true;
            options.check_files = std::vector{*wanted};
            options.build_tests = true;
            options.build_examples = true;
            options.build_benches = true;
            return build(ctx.root, options).and_then([&](BuildResult result) -> Result<CompileFor> {
                auto commands = read_compile_commands(result.build_dir);
                if (!commands) {
                    return forward_error(commands);
                }
                for (auto& c : *commands) {
                    const auto source = c.file.is_absolute() ? c.file : c.directory / c.file;
                    const auto normal = fs::weakly_canonical(source);
                    if (normal && *normal == *wanted && !c.arguments.empty()) {
                        return CompileFor{.result = std::move(result), .command = std::move(c)};
                    }
                }
                return fail("`{}` is not compiled by this build: name a source file (`.c`, `.cpp`, ...) of the "
                            "package or of a dependency, not a header",
                            file);
            });
        });
    });
}

/// `cx expand FILE`: the file after the preprocessor, on stdout.
Result<int> cmd_expand(const Matches& m) {
    const auto file = *m.positional(0);
    return compile_command_for(m, file).and_then([&](const CompileFor& found) -> Result<int> {
        const auto argv = inspect::preprocess_command(found.command.arguments, m.flag("line-markers"));
        term::status("Expanding", "`{}`", file);
        return process::run(argv, {.cwd = found.command.directory, .capture_stdout = true})
            .and_then([&](const process::Output& out) -> Result<int> {
                if (!out.ok()) {
                    return fail("the preprocessor failed on `{}` (exit code {})", file, out.exit_code);
                }
                std::print("{}", out.stdout_text);
                return 0;
            });
    });
}

/// `cx asm FILE [FILTER]`: the assembly the build's compiler writes for the file.
Result<int> cmd_asm(const Matches& m) {
    const auto file = *m.positional(0);
    const auto filter = m.positional(1);
    if (m.flag("intel") && m.flag("att")) {
        return fail("use either `--intel` or `--att`, not both");
    }
    const auto syntax = m.flag("intel") ? inspect::Syntax::Intel
                        : m.flag("att") ? inspect::Syntax::Att
                                        : inspect::Syntax::Default;
    return compile_command_for(m, file).and_then([&](const CompileFor& found) -> Result<int> {
        const auto dir = found.result.output_dir / "asm";
        const auto listing = dir / (path{file}.filename().string() + ".s");
        if (auto made = fs::create_directories(dir); !made) {
            return forward_error(made);
        }
        const auto argv = inspect::assembly_command(found.command.arguments, listing, syntax, m.flag("source"));
        term::status("Compiling", "`{}` to assembly", file);
        auto out = process::run(argv, {.cwd = found.command.directory, .stdout_to_stderr = true});
        if (!out) {
            return forward_error(out);
        }
        if (!out->ok()) {
            return fail("the compiler failed on `{}` (exit code {})", file, out->exit_code);
        }
        return fs::read_file(listing)
            .transform([&](std::string text) {
                return m.flag("source") ? inspect::annotate_source(text, found.command.directory) : text;
            })
            .and_then([&](const std::string& text) { return inspect::select_assembly(text, filter); })
            .transform_error(context(std::format("in `{}`", file)))
            .transform([](const std::string& text) {
                std::print("{}", text);
                return 0;
            });
    });
}

/// The debugger program for a kind; when it was only a default, the other of GDB and LLDB if it is missing.
Result<std::pair<inspect::Debugger, std::string>> find_debugger(inspect::Debugger kind, bool chosen) {
    const auto tool = [](inspect::Debugger k) {
        switch (k) {
        case inspect::Debugger::Gdb: return provision::Tool::Gdb;
        case inspect::Debugger::Lldb: return provision::Tool::Lldb;
        case inspect::Debugger::VisualStudio: return provision::Tool::Devenv;
        }
        return provision::Tool::Gdb;
    };
    auto found = provision::require(tool(kind));
    if (!found && !chosen && kind != inspect::Debugger::VisualStudio) {
        const auto other = kind == inspect::Debugger::Gdb ? inspect::Debugger::Lldb : inspect::Debugger::Gdb;
        if (auto fallback = provision::require(tool(other))) {
            return std::pair{other, fallback->program.string()};
        }
    }
    if (!found) {
        return forward_error(found);
    }
    return std::pair{kind, found->program.string()};
}

/// `cx debug`: builds, then starts the program `cx run` (or a test program) under a debugger.
Result<int> cmd_debug(const Matches& m) {
    std::optional<inspect::DebuggerChoice> chosen;
    if (const auto value = m.value("debugger")) {
        auto parsed = inspect::parse_debugger(*value);
        if (!parsed) {
            return forward_error(parsed);
        }
        chosen = *parsed;
    }
    const auto test = m.value("test");
    if (test && (m.value("bin") || m.value("example"))) {
        return fail("use only one of `--bin`, `--example` and `--test`");
    }
    const auto& args = m.trailing();
    return load_context(m).and_then([&](Context ctx) {
        auto located = [&]() -> Result<Located> {
            if (!test) {
                return run_target(m, ctx);
            }
            return scan_layouts(ctx).and_then(
                [&](const Layouts& layouts) { return find_target(layouts, Target::Kind::Test, *test); });
        }();
        if (!located) {
            return Result<int>{std::unexpected(located.error())};
        }
        return context_build_options(m, ctx)
            .and_then([&](BuildOptions options) {
                if (ctx.is_workspace()) {
                    options.package = located->package;
                }
                if (located->target.kind == Target::Kind::Example) {
                    add_example(options, *located);
                }
                options.build_tests = test.has_value();
                return build(ctx.root, options);
            })
            .and_then([&](const BuildResult& result) -> Result<int> {
                const auto* built = find_built(result, located->package);
                const auto& features = built != nullptr ? built->features : result.resolution.root_features;
                if (auto ok = check_features(located->target, features); !ok) {
                    return forward_error(ok);
                }
                // Tests run in their package's directory (ctest's WORKING_DIRECTORY); programs where cx runs.
                path program;
                std::optional<path> cwd;
                if (located->target.kind == Target::Kind::Test) {
                    const bool qualify = result.resolution.root.workspace_members.size() > 1;
                    program = test_program_path(result.build_dir, result.profile, located->package, located->target,
                                                qualify);
                    if (built != nullptr) {
                        cwd = built->manifest.root;
                    }
                } else {
                    program = executable_path(result.output_dir, located->target);
                }
                // A cross build is debugged through its runner when that can wait for a debugger.
                if (!result.toolchain.runner.empty()) {
                    if (!inspect::runner_supports_debugging(result.toolchain.runner)) {
                        return fail("`cx debug` can't debug through the runner `{}`: only QEMU's user mode (`-g "
                                    "<port>`) waits for a debugger; run the program on the target and attach there",
                                    result.toolchain.runner.front());
                    }
                    const auto port = m.value("gdb-port").value_or("1234");
                    auto argv = result.toolchain.runner;
                    argv.insert(argv.end(), {"-g", port, program.string()});
                    argv.insert(argv.end(), args.begin(), args.end());
                    term::note(std::format("the program waits for a debugger on port {}; attach with `gdb-multiarch "
                                           "{} -ex \"target remote :{}\"`",
                                           port, program.string(), port));
                    term::status("Running", "`{}`", process::to_display(argv));
                    std::fflush(stderr);
                    return process::run(argv, {.cwd = cwd, .forward_interrupt = true})
                        .transform([](const process::Output& out) { return out.exit_code; });
                }
                std::pair<inspect::Debugger, std::string> debugger;
                if (chosen && chosen->program) {
                    debugger = {chosen->kind, *chosen->program};
                } else {
                    auto kind = chosen ? chosen->kind : inspect::Debugger::Gdb;
                    if (!chosen) {
                        auto commands = read_compile_commands(result.build_dir);
                        const bool known = commands && !commands->empty() && !commands->front().arguments.empty();
                        kind = inspect::default_debugger(known ? commands->front().arguments.front() : "c++");
                    }
                    auto found = find_debugger(kind, chosen.has_value());
                    if (!found) {
                        return forward_error(found);
                    }
                    debugger = *found;
                }
                const auto argv = inspect::debugger_command(debugger.first, debugger.second, program, args);
                term::status("Debugging", "`{}`", process::to_display(argv));
                std::fflush(stderr);
                return process::run(argv, {.cwd = cwd, .forward_interrupt = true})
                    .transform([](const process::Output& out) { return out.exit_code; });
            });
    });
}

/// `cx doc`: like `cargo doc`, the package's API reference and that of every cx package
/// it depends on, linked to each other (see doc.hpp).
Result<int> cmd_doc(const Matches& m) {
    return load_context(m).and_then([&](const Context& ctx) -> Result<int> {
        auto options = resolve_options(m);
        ctx.adjust(options);
        return resolve(ctx.root, options).and_then([&](const Resolution& res) -> Result<int> {
            const doc::Options doc_options{.no_deps = m.flag("no-deps"),
                                           .private_items = m.flag("document-private-items")};
            std::vector<std::string> roots;
            for (const auto* manifest : ctx.packages()) {
                roots.push_back(manifest->name);
            }
            const auto* root_manifest = ctx.is_workspace() ? nullptr : &ctx.root;
            const auto units = doc::plan(res, roots, root_manifest, doc_options);
            return doc::generate(units, ctx.root.target_dir(), doc_options)
                .and_then([&](const doc::Generated& generated) -> Result<int> {
                    term::status("Finished", "documentation for {} package{} ({} generated now)", units.size(),
                                 units.size() == 1 ? "" : "s", generated.documented);
                    term::status("Generated", "`{}`", generated.index.string());
                    if (m.flag("open")) {
                        return tools::open_in_browser(generated.index).transform([] { return 0; });
                    }
                    return 0;
                });
        });
    });
}

// --- audit / verify ---------------------------------------------------------

/// The advisory database as a directory: a local path, or a git repository fetched
/// into the cache like a git dependency.
Result<path> advisory_database(const Matches& m) {
    const auto db = m.value("db") ? m.value("db") : config::current().audit_database();
    if (!db) {
        return fail("no advisory database is configured: pass `--db <GIT URL or DIR>`, or set `audit.database` in "
                    "`.cx/config.toml` (or CX_AUDIT_DB)");
    }
    if (auto local = registry::file_url_path(*db)) {
        return *local;
    }
    if (db->find("://") == std::string::npos && fs::is_directory(*db)) {
        return path{*db};
    }
    GitSource source;
    source.url = *db;
    return git::resolve("advisory-db", source).and_then([&](const std::string& commit) {
        return git::checkout("advisory-db", source, commit);
    });
}

Result<Lockfile> project_lockfile(const Project& project) {
    const auto file = project.root_manifest().lockfile_path();
    if (!fs::exists(file)) {
        return fail("`{}` doesn't exist yet; run `cx build` or `cx update` to create it", file.string());
    }
    return load_lockfile(file);
}

/// How many vulnerabilities and warnings the advisory database has for cx.lock (printed as found).
struct AdvisoryCounts {
    std::size_t vulnerabilities = 0;
    std::size_t warnings = 0;
};

Result<AdvisoryCounts> audit_advisories(const Matches& m, const Lockfile& lock) {
    return advisory_database(m)
        .and_then([](const path& dir) { return audit::load_database(dir); })
        .transform([&](const std::vector<audit::Advisory>& advisories) {
            const auto findings = audit::check(lock, advisories);
            AdvisoryCounts counts;
            for (const auto& f : findings) {
                const bool warning = f.is_warning();
                (warning ? counts.warnings : counts.vulnerabilities) += 1;
                const auto label =
                    warning ? std::format("warning ({})", *f.advisory->informational) : std::string{"vulnerability"};
                std::println("{}: {} v{}: {}: {}",
                             term::paint(label, warning ? term::Style::Warning : term::Style::Error, term::Stream::Out),
                             bold(f.package->name), f.package->version, f.advisory->id, f.advisory->title);
                std::string ranges;
                for (const auto& r : f.advisory->affected_text) {
                    ranges += (ranges.empty() ? "" : " or ") + r;
                }
                std::string fixed;
                for (const auto& r : f.advisory->patched) {
                    fixed += (fixed.empty() ? "" : " or ") + r;
                }
                std::println("  affected: {}{}", ranges, fixed.empty() ? "" : "; patched: " + fixed);
                if (f.advisory->url) {
                    std::println("  {}", dim(*f.advisory->url));
                }
            }
            term::status("Scanned", "{} locked packages against {} advisories", lock.packages.size(),
                         advisories.size());
            return counts;
        });
}

/// Indents every line of `text` by `prefix`.
std::string indented(std::string_view text, std::string_view prefix) {
    std::string out;
    for (auto line : text | std::views::split('\n')) {
        if (!std::ranges::empty(line)) {
            out += std::string{prefix} + std::string{line.begin(), line.end()} + "\n";
        }
    }
    return out;
}

/// Checks the resolution against the root's `[policy]` and prints each violation
/// with its path from the root and the exception that would allow it. Returns the failures.
Result<std::size_t> audit_policy(const Project& project, const PolicySpec& spec) {
    Manifest root = project.workspace ? workspace_root_manifest(*project.workspace, {}) : *project.package;
    ResolveOptions options;
    options.locked = true;        // a report: never change cx.lock
    options.all_platforms = true; // every platform's dependencies, and every feature's
    options.check_links = false;
    options.features.all_features = !project.workspace;
    return resolve(root, options)
        .transform_error(context("the policy is checked against cx.lock as it is; run `cx lock` first"))
        .transform([&](const Resolution& res) {
            const auto report = policy::check(spec, sbom::components(res, true), res.root.workspace_members);
            std::size_t failures = 0;
            for (const auto& v : report.violations) {
                failures += v.warning ? 0 : 1;
                const auto scope = v.scope == sbom::Scope::Dev     ? std::string{" (dev-dependency)"}
                                   : v.scope == sbom::Scope::Build ? std::string{" (build-dependency)"}
                                                                   : std::string{};
                std::println("{}: {}{}{}: {}",
                             term::paint(v.warning ? "warning" : "denied",
                                         v.warning ? term::Style::Warning : term::Style::Error, term::Stream::Out),
                             bold(v.package), v.version ? " v" + *v.version : std::string{}, scope, v.reason);
                if (auto path = tree::why(res, v.package)) {
                    std::print("{}", indented(*path, "    "));
                }
                if (!v.exception.empty()) {
                    std::println("  {}", dim("if it's intended, add to cx.toml:"));
                    std::print("{}", indented(v.exception, "    "));
                }
            }
            for (const auto& name : report.unused_exceptions) {
                term::warn(std::format("the `[[policy.exception]]` for `{}` allows nothing; remove it", name));
            }
            term::status("Checked", "{} packages against [policy]", report.checked);
            return failures;
        });
}

Result<int> cmd_audit(const Matches& m) {
    const auto deny = m.values("deny");
    for (const auto& d : deny) {
        if (d != "warnings") {
            return fail("unknown `--deny` value `{}` (expected `warnings`)", d);
        }
    }
    return load_project().and_then([&](const Project& project) -> Result<int> {
        const auto& spec = project.root_manifest().policy;
        const bool policy_only = m.flag("policy-only");
        if (policy_only && !spec) {
            return fail("`--policy-only`: `{}` has no [policy]", project.root_manifest().manifest_path().string());
        }
        const bool has_database = m.value("db") || config::current().audit_database();
        AdvisoryCounts counts;
        if (!policy_only && (has_database || !spec)) {
            auto lock = project_lockfile(project);
            if (!lock) {
                return forward_error(lock);
            }
            auto found = audit_advisories(m, *lock);
            if (!found) {
                return forward_error(found);
            }
            counts = *found;
        } else if (!policy_only) {
            term::note("no advisory database is configured (`audit.database` or `--db`), so only [policy] is checked");
        }
        std::size_t policy_failures = 0;
        if (spec) {
            auto checked = audit_policy(project, *spec);
            if (!checked) {
                return forward_error(checked);
            }
            policy_failures = *checked;
        }
        std::vector<std::string> problems;
        if (counts.vulnerabilities > 0 || (counts.warnings > 0 && !deny.empty())) {
            problems.push_back(std::format("{} vulnerabilit{} and {} warning{}{}", counts.vulnerabilities,
                                           counts.vulnerabilities == 1 ? "y" : "ies", counts.warnings,
                                           counts.warnings == 1 ? "" : "s",
                                           counts.vulnerabilities == 0 ? " (denied with `--deny warnings`)" : ""));
        }
        if (policy_failures > 0) {
            problems.push_back(std::format("{} policy violation{}", policy_failures, policy_failures == 1 ? "" : "s"));
        }
        if (!problems.empty()) {
            return fail_kind(ErrorKind::Audit, "cx.lock has {}",
                             problems.size() == 1 ? problems[0] : problems[0] + " and " + problems[1]);
        }
        if (counts.warnings > 0) {
            term::warn(std::format("{} advisor{} with warnings", counts.warnings, counts.warnings == 1 ? "y" : "ies"));
        }
        return 0;
    });
}

Result<int> cmd_sbom(const Matches& m) {
    auto format = sbom::parse_format(m.value("format").value_or("cyclonedx"));
    if (!format) {
        return forward_error(format);
    }
    sbom::Options options{
        .format = *format, .include_dev = m.flag("include-dev"), .tool_version = std::string{kVersion}};
    // Reproducible builds set SOURCE_DATE_EPOCH; without it the document has no timestamp.
    if (const char* epoch = std::getenv("SOURCE_DATE_EPOCH"); epoch != nullptr && *epoch != '\0') {
        std::int64_t value = 0;
        const std::string_view text{epoch};
        const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec != std::errc{} || ptr != text.data() + text.size()) {
            return fail("`SOURCE_DATE_EPOCH` must be a number of seconds since 1970, not `{}`", text);
        }
        options.epoch = value;
    }
    return load_context(m).and_then([&](const Context& ctx) {
        auto resolve_with = resolve_options(m);
        ctx.adjust(resolve_with);
        return resolve(ctx.root, resolve_with).and_then([&](const Resolution& res) -> Result<int> {
            if (m.flag("with-vulnerabilities")) {
                auto advisories =
                    advisory_database(m).and_then([](const path& dir) { return audit::load_database(dir); });
                if (!advisories) {
                    return forward_error(advisories);
                }
                for (const auto& f : audit::check(res.lockfile, *advisories)) {
                    if (f.is_warning()) {
                        continue;
                    }
                    std::string affected;
                    for (const auto& r : f.advisory->affected_text) {
                        affected += (affected.empty() ? "" : " or ") + r;
                    }
                    std::string patched;
                    for (const auto& r : f.advisory->patched) {
                        patched += (patched.empty() ? "" : " or ") + r;
                    }
                    options.vulnerabilities.push_back({.id = f.advisory->id,
                                                       .package = f.package->name,
                                                       .title = f.advisory->title,
                                                       .url = f.advisory->url,
                                                       .affected = std::move(affected),
                                                       .patched = std::move(patched)});
                }
            }
            for (const auto& warning : sbom::license_warnings(sbom::components(res, options.include_dev))) {
                term::warn(warning);
            }
            return sbom::generate(res, options).and_then([&](const std::string& text) -> Result<int> {
                if (const auto output = m.value("output")) {
                    return fs::write_file(*output, text).transform([&] {
                        term::status("Wrote", "{} ({})", *output,
                                     options.format == sbom::Format::Spdx ? "SPDX 2.3" : "CycloneDX 1.6");
                        return 0;
                    });
                }
                std::print("{}", text);
                return 0;
            });
        });
    });
}

/// The configured registry name for an index URL (nullopt: the default), for its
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

/// "git+<url>?tag=<tag>" (as in cx.lock) back into a GitSource.
GitSource parse_git_source(std::string_view id) {
    GitSource out;
    auto rest = id.substr(4);
    for (const auto& [marker, slot] : {std::pair{"?tag=", &out.tag}, std::pair{"?branch=", &out.branch},
                                       std::pair{"?rev=", &out.rev}}) {
        if (const auto at = rest.rfind(marker); at != std::string_view::npos) {
            *slot = std::string{rest.substr(at + std::string_view{marker}.size())};
            rest = rest.substr(0, at);
            break;
        }
    }
    out.url = std::string{rest};
    return out;
}

/// `cx verify --rebuild`: builds the project, then a copy of it next to it (so
/// relative path dependencies still resolve) at another path, and compares their outputs.
Result<int> verify_rebuild(const Matches& m) {
    return load_context(m).and_then([&](const Context& ctx) -> Result<int> {
        auto options = build_options(m);
        if (!options) {
            return forward_error(options);
        }
        options->resolve.locked = true; // both builds use cx.lock as it is
        const auto root = ctx.root.root;
        auto epoch = reproducible::source_date_epoch(std::getenv("SOURCE_DATE_EPOCH") != nullptr
                                                         ? std::optional<std::string>{std::getenv("SOURCE_DATE_EPOCH")}
                                                         : std::nullopt,
                                                     reproducible::last_commit_time(root));
        if (!epoch) {
            return forward_error(epoch);
        }
        options->source_date_epoch = *epoch; // the copy has no .git
        auto first = build(ctx.root, *options);
        if (!first) {
            return forward_error(first);
        }
        if (!first->profile.reproducible) {
            term::warn(std::format("profile `{0}` doesn't set `reproducible = true`, so the builds will likely differ; "
                                   "add it to `[profile.{0}]` in cx.toml",
                                   first->profile.name));
        }
        const auto copy = root.parent_path() / ("." + root.filename().string() + "-cx-rebuild");
        term::status("Rebuilding", "a copy in `{}`", copy.string());
        auto compared =
            fs::copy_tree(root, copy)
                .and_then([&] { return find_project(copy); })
                .and_then([&](const Project& project) {
                    Manifest copy_root =
                        project.workspace
                            ? workspace_root_manifest(*project.workspace, {.member = ctx.member, .features = {}})
                            : *project.package;
                    return build(copy_root, *options);
                })
                .and_then([&](const BuildResult& second) -> Result<int> {
                    auto a = reproducible::hash_outputs(first->output_dir, first->outputs);
                    auto b = reproducible::hash_outputs(second.output_dir, second.outputs);
                    if (!a || !b) {
                        return forward_error(!a ? a : b);
                    }
                    const auto result = reproducible::compare(*a, *b);
                    const auto diffoscope = process::find_program("diffoscope");
                    for (const auto& file : result.differ) {
                        std::println("{}: {}", term::paint("differs", term::Style::Error, term::Stream::Out), file);
                        if (diffoscope) {
                            (void)process::run({diffoscope->string(), (first->output_dir / file).string(),
                                                (second.output_dir / file).string()});
                        }
                    }
                    for (const auto& file : result.missing) {
                        std::println("{}: {} (built only once)",
                                     term::paint("differs", term::Style::Error, term::Stream::Out), file);
                    }
                    if (!result.same()) {
                        return fail("{} of {} outputs differ between the two builds{}",
                                    result.differ.size() + result.missing.size(), a->size(),
                                    diffoscope ? std::string{} : std::string{"; install diffoscope to see how"});
                    }
                    term::status("Verified", "{} outputs are the same when built at another path", a->size());
                    return 0;
                });
        (void)fs::remove_all(copy);
        return compared;
    });
}

Result<int> cmd_verify(const Matches& m) {
    if (m.flag("rebuild")) {
        return verify_rebuild(m);
    }
    for (std::string_view option : {"release", "profile", "target", "jobs", "package", "workspace"}) {
        if (m.flag(option) || m.value(option)) {
            return fail("`--{}` only applies with `--rebuild`", option);
        }
    }
    return load_project().and_then([&](const Project& project) {
        return project_lockfile(project).and_then([&](const Lockfile& lock) -> Result<int> {
            std::map<std::string, registry::Index> indexes;
            std::vector<std::string> problems;
            std::size_t checked = 0;
            for (const auto& pkg : lock.packages) {
                Result<void> ok;
                if (pkg.source.starts_with("registry+")) {
                    const auto url = pkg.source.substr(9);
                    auto it = indexes.find(url);
                    if (it == indexes.end()) {
                        const auto name = registry_name_for(url);
                        auto index = discover::open_index(url, name);
                        if (!index) {
                            return forward_error(index);
                        }
                        it = indexes.emplace(url, std::move(*index)).first;
                    }
                    auto& index = it->second;
                    ok =
                        index.refresh(pkg.name)
                            .and_then([&](const auto*) { return index.find(pkg.name, pkg.version, pkg.revision); })
                            .and_then([&](const registry::IndexVersion* entry) -> Result<void> {
                                if (entry == nullptr) {
                                    return fail("{} {}{} is no longer in the registry at `{}`", pkg.name, pkg.version,
                                                pkg.revision == 1 ? "" : std::format(" (revision {})", pkg.revision),
                                                url);
                                }
                                if (pkg.checksum && entry->checksum != *pkg.checksum) {
                                    return fail("{} {}: the registry now says {}, but cx.lock has {}", pkg.name,
                                                pkg.version, entry->checksum, *pkg.checksum);
                                }
                                return index.download_uncached(pkg.name, *entry)
                                    .and_then([&](const std::string& bytes) -> Result<void> {
                                        const auto actual = "sha256:" + sha256_hex(bytes);
                                        if (actual != entry->checksum) {
                                            return fail("{} {}: the archive is {}, but the registry and cx.lock say {}",
                                                        pkg.name, pkg.version, actual, entry->checksum);
                                        }
                                        return {};
                                    });
                            });
                } else if (pkg.source.starts_with("git+") && pkg.commit) {
                    ok = git::verify_commit(pkg.name, parse_git_source(pkg.source), *pkg.commit);
                } else {
                    continue; // path packages have nothing to compare against
                }
                ++checked;
                if (ok) {
                    term::status("Verified", "{} v{}", pkg.name, pkg.version);
                } else {
                    problems.push_back(ok.error().message());
                }
            }
            if (!problems.empty()) {
                std::string list;
                for (const auto& p : problems) {
                    list += "\n  " + p;
                }
                return fail("{} of {} locked packages don't match cx.lock:{}", problems.size(), checked, list);
            }
            term::status("Finished", "{} locked packages match cx.lock", checked);
            return 0;
        });
    });
}

// --- install / uninstall ----------------------------------------------------

/// Where `cx install` builds a package that isn't a local project.
Result<path> install_workdir(std::string_view key) {
    return fs::cache_dir().transform([&](const path& cache) {
        auto dir = cache / "install" / fs::hex(fs::fnv1a(key)).substr(0, 12);
        cx::cache::touch(dir); // for `cx cache gc`
        return dir;
    });
}

/** @brief A version of a registry package chosen for `cx install NAME[@REQ]` or `cx x`. */
struct RegistryChoice {
    registry::Index index;
    std::string name;
    registry::IndexVersion entry;
};

/**
 * @brief The newest cx package version in a registry that matches `NAME[@REQ]`.
 *
 * @param spec `NAME` or `NAME@REQ` (a bare `@2` means `^2`)
 * @param registry `--registry`, nullopt for the default one
 * @param cached Answer from the index cache when it has the package (`cx x`: no request when it is warm)
 * @return The index and the entry, or an error when no version matches
 */
Result<RegistryChoice> registry_choice(std::string_view spec, const std::optional<std::string>& registry, bool cached) {
    const auto at = spec.find('@');
    const std::string name{spec.substr(0, at)};
    const std::string requirement = at == std::string_view::npos ? std::string{"*"} : std::string{spec.substr(at + 1)};
    auto range = VersionSet::parse_requirement(requirement);
    if (!range) {
        return forward_error(range);
    }
    return registry::registry_url(registry)
        .and_then([&](const std::string& url) { return discover::open_index(url, registry); })
        .and_then([&](registry::Index index) -> Result<RegistryChoice> {
            auto versions = cached ? index.versions(name, true) : index.refresh(name);
            if (!versions) {
                return forward_error(versions);
            }
            const registry::IndexVersion* chosen = nullptr;
            for (const auto& v : **versions) {
                const bool prerelease_ok = requirement.find('-') != std::string::npos;
                const bool allowed = !v.yanked && (!v.version.is_prerelease() || prerelease_ok);
                if (allowed && range->contains(v.version) && v.cx_package) {
                    chosen = &v; // oldest first, so the last match is the newest
                }
            }
            if (chosen == nullptr) {
                return fail("no cx package `{}` matching `{}` in the registry at `{}`", name, requirement, index.url());
            }
            auto entry = *chosen;
            return RegistryChoice{.index = std::move(index), .name = name, .entry = std::move(entry)};
        });
}

/// The package `cx install` installs, built from where it lives.
struct InstallSource {
    Manifest root;                    // what build() gets
    std::optional<std::string> member; // a workspace member
    std::string name;
    std::string version;
    std::string source;
    bool locked = false;
};

Result<InstallSource> install_source(const Matches& m) {
    const auto from_dir = [&](const path& dir, std::string source) -> Result<InstallSource> {
        return load_manifest(dir).transform([&](Manifest manifest) {
            InstallSource out;
            out.name = manifest.name;
            out.version = manifest.version;
            out.source = std::move(source);
            // A package that ships cx.lock is installed with exactly those versions.
            out.locked = fs::exists(manifest.lockfile_path());
            out.root = std::move(manifest);
            return out;
        });
    };
    if (const auto url = m.value("git")) {
        GitSource src;
        src.url = *url;
        src.tag = m.value("tag");
        src.branch = m.value("branch");
        src.rev = m.value("rev");
        return git::resolve("install", src).and_then([&](const std::string& commit) {
            return git::checkout("install", src, commit)
                .and_then([&](const path& checkout) {
                    return install_workdir(src.source_id() + commit).and_then([&](const path& work) {
                        return fs::copy_tree(checkout, work).transform([&] { return work; });
                    });
                })
                .and_then([&](const path& work) { return from_dir(work, src.source_id() + "#" + commit); });
        });
    }
    if (const auto local = m.value("path")) {
        return fs::absolute(*local).and_then(
            [&](const path& dir) { return from_dir(dir, "path+" + dir.generic_string()); });
    }
    if (const auto spec = m.positional(0)) {
        // NAME[@REQ] from a registry.
        return registry_choice(*spec, m.value("registry"), false).and_then([&](RegistryChoice choice) {
            return choice.index.fetch(choice.name, choice.entry).and_then([&](const path& extracted) {
                return install_workdir(choice.index.source_id() + choice.name + choice.entry.version.to_string())
                    .and_then([&](const path& work) {
                        return fs::copy_tree(extracted, work).transform([&] { return work; });
                    })
                    .and_then([&](const path& work) { return from_dir(work, choice.index.source_id()); });
            });
        });
    }
    return load_context(m).and_then([&](const Context& ctx) -> Result<InstallSource> {
        if (ctx.is_workspace() && !ctx.member) {
            return fail("`cx install` installs one package; choose the member with `-p <NAME>`");
        }
        const auto& package = ctx.is_workspace() ? *ctx.project.workspace->find(*ctx.member) : *ctx.project.package;
        InstallSource out;
        out.root = ctx.root;
        out.member = ctx.member;
        out.name = package.name;
        out.version = package.version;
        out.source = "path+" + package.root.generic_string();
        return out;
    });
}

/**
 * @brief Records an install in `<root>/.cx-installed.toml`, removing what the previous install of the
 *        package had and this one doesn't.
 *
 * @param root The prefix
 * @param record The package and its installed files
 * @param how Appended to the status line, e.g. " (prebuilt for linux-x86_64)"
 * @return 0, or an error from reading or writing the records
 */
Result<int> record_install(const path& root, install::Record record, std::string_view how) {
    auto records = install::read_records(root);
    if (!records) {
        return forward_error(records);
    }
    std::vector<std::string> stale;
    std::erase_if(*records, [&](const install::Record& r) {
        if (r.name != record.name) {
            return false;
        }
        for (const auto& f : r.files) {
            if (!std::ranges::contains(record.files, f)) {
                stale.push_back(f);
            }
        }
        return true;
    });
    if (auto removed = install::remove_files(root, stale); !removed) {
        return forward_error(removed);
    }
    const auto summary = std::format("{} v{} ({} files{}) into `{}`", record.name, record.version, record.files.size(),
                                     how, root.string());
    records->push_back(std::move(record));
    return install::write_records(root, std::move(*records)).transform([&] {
        term::status("Installed", "{}", summary);
        const auto bin = (root / "bin").string();
        const char* env_path = std::getenv("PATH");
        if (env_path == nullptr || std::string_view{env_path}.find(bin) == std::string_view::npos) {
            term::note(std::format("`{}` is not in PATH", bin));
        }
        return 0;
    });
}

/** Whether a command asks for nothing but a package's defaults, which is what a prebuilt binary was built with. */
bool prebuilt_fits(const Matches& m) {
    return !m.flag("build") && !m.value("profile") && !m.flag("debug") && !m.flag("lib") &&
           m.values("features").empty() && !m.flag("no-default-features") && !m.flag("all-features");
}

/** `cx install NAME[@REQ]` with a prebuilt binary: its programs copied into `<root>/bin`. */
Result<int> install_prebuilt(const path& root, const RegistryChoice& choice, const registry::IndexBinary& binary) {
    const auto version = choice.entry.version.to_string();
    term::status("Downloading", "{} v{} (prebuilt for {})", choice.name, version, binary.platform);
    return install_workdir(
               std::format("{}{}{}prebuilt{}", choice.index.source_id(), choice.name, version, binary.platform))
        .and_then([&](const path& work) { return registry::unpack_binary(choice.index, binary, work); })
        .and_then([&](const std::vector<path>& programs) -> Result<int> {
            std::vector<std::string> files;
            for (const auto& program : programs) {
                const auto dest = root / "bin" / program.filename();
                auto copied = fs::read_file(program).and_then(
                    [&](const std::string& bytes) { return fs::write_file(dest, bytes); });
                if (!copied) {
                    return forward_error(copied);
                }
                std::error_code ec;
                std::filesystem::permissions(dest,
                                             std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
                                                 std::filesystem::perms::group_exec |
                                                 std::filesystem::perms::others_read |
                                                 std::filesystem::perms::others_exec,
                                             ec);
                files.push_back("bin/" + program.filename().string());
            }
            std::ranges::sort(files);
            return record_install(root,
                                  {.name = choice.name,
                                   .version = version,
                                   .source = choice.index.source_id(),
                                   .files = std::move(files)},
                                  std::format(", prebuilt for {}", binary.platform));
        });
}

Result<int> cmd_install(const Matches& m) {
    const bool lib = m.flag("lib");
    auto root = m.value("root") ? fs::absolute(*m.value("root")) : install::default_root();
    if (!root) {
        return forward_error(root);
    }
    // A registry package with a prebuilt binary for this machine isn't compiled, unless --build says so.
    if (const auto spec = m.positional(0); spec && prebuilt_fits(m)) {
        auto choice = registry_choice(*spec, m.value("registry"), false);
        if (!choice) {
            return forward_error(choice);
        }
        if (const auto binary = registry::pick_binary(choice->entry.binaries, registry::this_machine())) {
            return install_prebuilt(*root, *choice, *binary);
        }
    }
    return install_source(m).and_then([&](const InstallSource& src) -> Result<int> {
        return build_options(m).and_then([&](BuildOptions options) -> Result<int> {
            // Installed programs are optimized unless asked otherwise.
            if (!m.value("profile") && !m.flag("debug")) {
                options.profile = "release";
            } else if (m.flag("debug")) {
                options.profile = "debug";
            }
            options.package = src.member;
            options.resolve.locked = options.resolve.locked || src.locked;
            if (lib) {
                options.install_lib = src.name;
            }
            return build(src.root, options).and_then([&](const BuildResult& result) -> Result<int> {
                const auto* built = find_built(result, src.name);
                if (built == nullptr) {
                    return fail("internal error: `{}` was not built", src.name);
                }
                if (built->layout.of(Target::Kind::Bin).empty() && !lib) {
                    return fail("package `{}` has no binaries to install; use `--lib` to install its library, "
                                "headers and CMake package config",
                                src.name);
                }
                std::vector<std::string> components{"bin"};
                if (lib) {
                    components.emplace_back("lib");
                }
                return install::run(result.build_dir, *root, components, result.profile.cmake_build_type())
                    .and_then([&](std::vector<std::string> files) {
                        return record_install(
                            *root,
                            {.name = src.name, .version = src.version, .source = src.source, .files = std::move(files)},
                            "");
                    });
            });
        });
    });
}

Result<int> cmd_uninstall(const Matches& m) {
    const auto name = *m.positional(0);
    auto root = m.value("root") ? fs::absolute(*m.value("root")) : install::default_root();
    if (!root) {
        return forward_error(root);
    }
    return install::read_records(*root).and_then([&](std::vector<install::Record> records) -> Result<int> {
        auto it = std::ranges::find(records, name, &install::Record::name);
        if (it == records.end()) {
            std::string installed;
            for (const auto& r : records) {
                installed += (installed.empty() ? "" : ", ") + r.name;
            }
            return fail("`{}` is not installed in `{}`{}", name, root->string(),
                        installed.empty() ? std::string{} : std::format(" (installed: {})", installed));
        }
        const auto record = *it;
        records.erase(it);
        return install::remove_files(*root, record.files)
            .and_then([&](std::size_t removed) {
                return install::write_records(*root, std::move(records)).transform([&] { return removed; });
            })
            .transform([&](std::size_t removed) {
                term::status("Removed", "{} v{} ({} files) from `{}`", record.name, record.version, removed,
                             root->string());
                return 0;
            });
    });
}

// --- x ----------------------------------------------------------------------

/** `cx x`'s directory for one package version and its settings, in `<cache>/runs/`. */
Result<path> run_dir(std::string_view key, std::string_view name, std::string_view version) {
    return fs::cache_dir().transform([&](const path& cache) {
        auto dir = cache / "runs" /
                   std::format("{}-{}-{}", package_file_name(name), version, fs::hex(fs::fnv1a(key)).substr(0, 12));
        cx::cache::touch(dir); // for `cx cache gc`
        return dir;
    });
}

/** The programs a finished `cx x` build or unpacked binary recorded (`cx-run.toml`: name -> path). */
std::map<std::string, path> recorded_programs(const path& dir) {
    std::map<std::string, path> out;
    auto doc = fs::read_file(dir / "cx-run.toml").and_then([](const std::string& text) { return toml::parse(text); });
    if (!doc) {
        return out;
    }
    if (const auto* programs = toml::find(*doc, "programs"); programs != nullptr && programs->is_table()) {
        for (const auto& [name, value] : programs->as_table()) {
            if (value.is_string() && fs::is_regular_file(dir / value.as_string())) {
                out.emplace(name, dir / value.as_string());
            }
        }
    }
    return out;
}

/** Writes `cx-run.toml`, which makes `dir` a finished `cx x` entry. */
Result<std::map<std::string, path>> record_programs(const path& dir, const std::map<std::string, path>& programs) {
    std::string text = "# The programs of this `cx x` entry.\n[programs]\n";
    for (const auto& [name, program] : programs) {
        text += std::format("{} = {}\n", toml::format_key(name),
                            toml::quote(program.lexically_relative(dir).generic_string()));
    }
    return fs::write_file(dir / "cx-run.toml", text).transform([&] { return programs; });
}

/** Builds a registry package for `cx x` in `dir` (once) and returns its programs. */
Result<std::map<std::string, path>> x_build(const Matches& m, RegistryChoice& choice, const path& dir) {
    if (auto done = recorded_programs(dir); !done.empty()) {
        return done;
    }
    const auto source = dir / "source";
    return choice.index.fetch(choice.name, choice.entry)
        .and_then([&](const path& extracted) { return fs::copy_tree(extracted, source); })
        .and_then([&] { return load_manifest(source); })
        .and_then([&](const Manifest& manifest) {
            return build_options(m).and_then([&](BuildOptions options) {
                options.profile = m.value("profile").value_or("release");
                // A package that ships cx.lock is built with exactly those versions.
                options.resolve.locked = options.resolve.locked || fs::exists(manifest.lockfile_path());
                return build(manifest, options)
                    .and_then([&](const BuildResult& result) -> Result<std::map<std::string, path>> {
                        const auto* built = find_built(result, manifest.name);
                        std::map<std::string, path> programs;
                        if (built != nullptr) {
                            for (const auto& target : built->layout.of(Target::Kind::Bin)) {
                                programs.emplace(target->name, executable_path(result.output_dir, *target));
                            }
                        }
                        if (programs.empty()) {
                            return fail("`{}` has no programs to run", manifest.name);
                        }
                        return record_programs(dir, programs);
                    });
            });
        });
}

/** Unpacks a prebuilt binary for `cx x` in `dir` (once) and returns its programs. */
Result<std::map<std::string, path>> x_prebuilt(const RegistryChoice& choice, const registry::IndexBinary& binary,
                                               const path& dir) {
    if (auto done = recorded_programs(dir); !done.empty()) {
        return done;
    }
    term::status("Downloading", "{} v{} (prebuilt for {})", choice.name, choice.entry.version, binary.platform);
    return registry::unpack_binary(choice.index, binary, dir / "files").and_then([&](const std::vector<path>& files) {
        std::map<std::string, path> programs;
        for (std::size_t i = 0; i < files.size() && i < binary.bins.size(); ++i) {
            programs.emplace(binary.bins[i], files[i]);
        }
        return record_programs(dir, programs);
    });
}

/** `cx x [--from PACKAGE] NAME[@REQ] [-- ARGS...]`: runs a registry package's program without installing it. */
Result<int> cmd_x(const Matches& m) {
    const auto first = *m.positional(0);
    const auto from = m.value("from");
    // Without --from, NAME is the package and its program; with it, NAME is the program.
    const auto spec = from.value_or(first);
    std::string program = from ? first : first.substr(0, first.find('@'));
    if (from && first.find('@') != std::string::npos) {
        return fail_kind(ErrorKind::Usage,
                         "with `--from`, `{}` names a program; put the version on the package: "
                         "`cx x --from {}@<REQ> {}`",
                         first, *from, first.substr(0, first.find('@')));
    }
    return registry_choice(spec, m.value("registry"), !m.flag("refresh")).and_then([&](RegistryChoice choice) {
        const auto version = choice.entry.version.to_string();
        std::optional<registry::IndexBinary> binary;
        if (prebuilt_fits(m)) {
            binary = registry::pick_binary(choice.entry.binaries, registry::this_machine());
            // Only when it has the program; otherwise building may still provide it.
            if (binary && !std::ranges::contains(binary->bins, program) && binary->bins.size() != 1) {
                binary.reset();
            }
        }
        // Written out by hand as `["a", "b"]`: libstdc++ before 15 can't format ranges.
        std::string features = "[";
        for (const auto& feature : m.values("features")) {
            features += std::format("{}\"{}\"", features.size() == 1 ? "" : ", ", feature);
        }
        features += "]";
        Result<std::map<std::string, path>> programs =
            binary ? run_dir(std::format("{}\n{}\n{}\nprebuilt\n{}", choice.index.source_id(), choice.name, version,
                                         binary->checksum),
                             choice.name, version)
                         .and_then([&](const path& dir) { return x_prebuilt(choice, *binary, dir); })
                   : run_dir(std::format("{}\n{}\n{}\n{}\n{}\n{}{}", choice.index.source_id(), choice.name, version,
                                         m.value("profile").value_or("release"), features,
                                         m.flag("no-default-features"), m.flag("all-features")),
                             choice.name, version)
                         .and_then([&](const path& dir) { return x_build(m, choice, dir); });
        return programs.and_then([&](const std::map<std::string, path>& found) -> Result<int> {
            auto it = found.find(program);
            // A package with one program runs it, whatever it is called.
            if (it == found.end() && !from && found.size() == 1) {
                it = found.begin();
            }
            if (it == found.end()) {
                std::string names;
                for (const auto& [name, _] : found) {
                    names += std::format("{}`{}`", names.empty() ? "" : ", ", name);
                }
                return fail("`{}` {} has no program `{}`; it has {} (pick one with `cx x --from {} <PROGRAM>`)",
                            choice.name, version, program, names, choice.name);
            }
            return run_executable(it->second, m.trailing());
        });
    });
}

// --- dist -------------------------------------------------------------------

/** `SOURCE_DATE_EPOCH` for the archives: the environment's, else the last commit's time, else 0. */
Result<std::int64_t> dist_epoch(const path& dir) {
    std::optional<std::string> from_environment;
    if (const char* value = std::getenv("SOURCE_DATE_EPOCH"); value != nullptr && *value != '\0') {
        from_environment = value;
    }
    return reproducible::source_date_epoch(from_environment, reproducible::last_commit_time(dir))
        .and_then([](const std::string& text) { return parse_number<std::int64_t>(text, "SOURCE_DATE_EPOCH"); });
}

/**
 * @brief Builds one target of `cx dist` and writes its archive into `out`.
 *
 * @param m The command line
 * @param ctx The project
 * @param package The package whose programs are packed
 * @param triple `--target`, or nullopt for the host
 * @param out The output directory
 * @param mtime The archive entries' time
 * @return The build (for the SBOM), or an error
 */
Result<BuildResult> dist_target(const Matches& m, const Context& ctx, const Manifest& package,
                                const std::optional<std::string>& triple, const path& out, std::int64_t mtime) {
    const auto& spec = *package.dist;
    return build_options(m)
        .and_then([&](BuildOptions options) {
            options.profile = m.value("profile").value_or(spec.profile.value_or("release"));
            options.platform = triple;
            options.package = ctx.member;
            return build(ctx.root, options);
        })
        .and_then([&](BuildResult result) -> Result<BuildResult> {
            const auto* built = find_built(result, package.name);
            if (built == nullptr || built->layout.of(Target::Kind::Bin).empty()) {
                return fail("`{}` has no programs, so `cx dist` has nothing to pack", package.name);
            }
            const auto platform = dist::platform_name(triple);
            const bool zip = dist::for_windows(triple);
            const auto file = dist::archive_name(package.name, package.version, platform, zip);
            const auto top = std::format("{}-{}-{}", package_file_name(package.name), package.version, platform);
            const auto stage = out / ".stage" / platform;
            auto packed = fs::remove_all(stage)
                              .and_then([&](std::uintmax_t) {
                                  return install::run(result.build_dir, stage, {"bin"},
                                                      result.profile.cmake_build_type(), spec.strip);
                              })
                              .and_then([&](const std::vector<std::string>&) {
                                  return dist::collect(stage, package.root, spec.include);
                              })
                              .and_then([&](const std::vector<dist::File>& files) {
                                  return dist::pack(files, top, zip, mtime).and_then([&](const std::string& bytes) {
                                      return fs::write_file(out / file, bytes).transform([&] { return files.size(); });
                                  });
                              })
                              .transform([&](std::size_t count) {
                                  term::status("Packed", "`{}` ({} files)", (out / file).string(), count);
                              });
            (void)fs::remove_all(out / ".stage");
            if (!packed) {
                return forward_error(packed);
            }
            return result;
        });
}

/** `cx dist`: archives of the package's programs, their manifest, checksums, SBOM and install scripts. */
Result<int> cmd_dist(const Matches& m) {
    if (m.flag("all-targets") && m.value("target")) {
        return fail_kind(ErrorKind::Usage, "`--all-targets` builds `[dist] targets`; leave out `--target`");
    }
    if (m.flag("manifest-only") && (m.flag("all-targets") || m.value("target"))) {
        return fail_kind(ErrorKind::Usage,
                         "`--manifest-only` builds nothing; leave out `--target` and `--all-targets`");
    }
    return load_context(m).and_then([&](const Context& ctx) -> Result<int> {
        if (ctx.is_workspace() && !ctx.member) {
            return fail_kind(ErrorKind::Usage,
                             "`cx dist` packs one package's programs; choose the member with `-p <NAME>`");
        }
        Manifest package = ctx.is_workspace() ? *ctx.project.workspace->find(*ctx.member) : *ctx.project.package;
        if (!package.dist) {
            package.dist = DistSpec{};
        }
        const auto& spec = *package.dist;
        auto version = Version::parse(package.version);
        auto mtime = dist_epoch(package.root);
        if (!version || !mtime) {
            return version ? forward_error(mtime) : forward_error(version);
        }
        const auto out = ctx.root.target_dir() / "dist";
        if (auto created = fs::create_directories(out); !created) {
            return forward_error(created);
        }
        // What to build: `--target`, `[dist] targets` (with --all-targets), else the host.
        std::vector<std::optional<std::string>> targets;
        if (m.flag("all-targets") && !spec.targets.empty()) {
            for (const auto& triple : spec.targets) {
                // A target is built here only if cx finds a toolchain for it.
                auto toolchain = resolve_toolchain(ctx.root, config::current(), triple);
                if (!toolchain) {
                    term::note(std::format("skipping `{}`: {}", triple, toolchain.error().message()));
                    continue;
                }
                targets.emplace_back(triple);
            }
            if (targets.empty()) {
                return fail("none of `[dist] targets` can be built here (see the notes above)");
            }
        } else if (!m.flag("manifest-only")) {
            targets.push_back(m.value("target"));
        }
        std::optional<BuildResult> first;
        for (const auto& triple : targets) {
            auto built = dist_target(m, ctx, package, triple, out, *mtime);
            if (!built) {
                return forward_error(built);
            }
            if (!first) {
                first = std::move(*built);
            }
        }
        // The manifest and checksums cover every archive of this version in the directory.
        auto release = dist::scan(out, package.name, *version);
        if (!release) {
            return forward_error(release);
        }
        const auto manifest_file = out / spec.manifest.value_or(std::string{dist::kManifestFile});
        Result<void> written =
            fs::write_if_changed(manifest_file, self_update::format_release(*release))
                .and_then([&](bool) { return fs::write_if_changed(out / "SHA256SUMS", dist::sha256sums(*release)); })
                .transform([](bool) {});
        if (spec.sbom && first) {
            written = std::move(written).and_then([&] {
                return sbom::generate(
                           first->resolution,
                           {.format = sbom::Format::CycloneDx, .epoch = *mtime, .tool_version = std::string{kVersion}})
                    .and_then([&](const std::string& document) {
                        return fs::write_if_changed(
                            out / std::format("{}-{}.cdx.json", package_file_name(package.name), package.version),
                            document);
                    })
                    .transform([](bool) {});
            });
        } else if (spec.sbom) {
            term::note("`--manifest-only` builds nothing, so it writes no SBOM; run `cx dist` for that");
        }
        const dist::Installer installer{
            .name = package.name, .url = spec.url.value_or(""), .manifest = manifest_file.filename().string()};
        for (const auto& kind : spec.installers) {
            written = std::move(written).and_then([&] {
                const bool shell = kind == "shell";
                return fs::write_if_changed(out / (shell ? "install.sh" : "install.ps1"),
                                            shell ? dist::shell_installer(installer)
                                                  : dist::powershell_installer(installer))
                    .transform([](bool) {});
            });
        }
        // A signature of an older manifest would be wrong, so without --sign there is none.
        written = std::move(written).and_then([&]() -> Result<void> {
            const auto signature = manifest_file.string() + ".sig";
            if (const auto key = m.value("sign")) {
                return read_secret_key(*key).and_then(
                    [&](const signing::SecretKey& secret) { return sign_file(manifest_file, secret); });
            }
            return fs::remove_all(signature).transform([](std::uintmax_t) {});
        });
        return written.transform([&] {
            term::status("Finished", "{} {} for {} platform{} in `{}`", package.name, package.version,
                         release->assets.size(), release->assets.size() == 1 ? "" : "s", out.string());
            return 0;
        });
    });
}

// --- vendor -----------------------------------------------------------------

Result<int> cmd_vendor(const Matches& m) {
    if (std::getenv("CX_VENDOR") != nullptr) {
        return fail("`cx vendor` copies the real sources, so it can't run with CX_VENDOR set; unset it first");
    }
    return load_project().and_then([&](const Project& project) {
        const auto& root = project.root_manifest();
        const path chosen{m.value("dir").value_or("vendor")};
        const auto dir = (chosen.is_absolute() ? chosen : root.root / chosen).lexically_normal();
        // Vendor from the registries and git, not from an earlier vendor directory.
        auto settings = config::current();
        settings.entries.erase("source.vendor");
        config::set_current(std::move(settings));
        // Every feature on, so the vendored sources cover every build cx.lock allows.
        ResolveOptions options;
        options.locked = m.flag("locked");
        options.features.all_features = true;
        options.all_platforms = true;
        options.check_links = false;
        auto resolved = project.workspace
                            ? resolve(workspace_root_manifest(*project.workspace, {.features = {.all_features = true}}),
                                      options)
                            : resolve(*project.package, options);
        return std::move(resolved)
            .and_then([&](const Resolution& res) { return vendor::write(res, dir); })
            .transform([&](std::size_t count) {
                term::status("Vendored", "{} package{} into `{}`", count, count == 1 ? "" : "s", dir.string());
                const auto shown = dir.lexically_relative(root.root).generic_string();
                std::println("To build with the vendored sources, add this to `.cx/config.toml`:\n\n[source]\n"
                             "vendor = {}",
                             toml::quote(shown.empty() || shown.starts_with("..") ? dir.generic_string() : shown));
                return 0;
            });
    });
}

// --- fetch ------------------------------------------------------------------

/**
 * @brief `cx fetch --tools`: the compiler and the programs a build of this project runs, where cx manages them.
 *
 * @param resolution The resolved project
 * @param triple `--target`, or nullopt for the host
 * @return Nothing, or an error when one can't be downloaded
 */
Result<void> fetch_tools(const Resolution& resolution, const std::optional<std::string>& triple) {
    const auto uses = [&](ResolvedPackage::Kind kind) {
        return std::ranges::any_of(resolution.packages, [&](const ResolvedPackage& p) { return p.kind == kind; });
    };
    // Asked for by name, so `--locked` (which is about cx.lock here) doesn't keep a compiler from being downloaded.
    if (auto toolchain = resolve_toolchain(resolution.root, config::current(), triple); !toolchain) {
        return forward_error(toolchain);
    }
    const bool host_programs = !resolution.root_build_dependencies.empty() ||
                               std::ranges::any_of(resolution.packages, [](const ResolvedPackage& p) {
                                   return !p.build_dependencies.empty();
                               });
    if (triple && host_programs) {
        if (auto host = resolve_toolchain(resolution.root, config::current(), std::nullopt); !host) {
            return forward_error(host);
        }
    }
    std::vector<provision::Tool> tools{provision::Tool::CMake, provision::Tool::Ninja};
    if (uses(ResolvedPackage::Kind::Conan)) {
        tools.push_back(provision::Tool::Conan);
    }
    if (uses(ResolvedPackage::Kind::Xmake)) {
        tools.push_back(provision::Tool::Xmake);
    }
    for (const auto tool : tools) {
        // Ninja may be missing (CMake's default generator builds then); the others may not.
        auto found = tool == provision::Tool::Ninja
                         ? provision::locate(tool).transform([](const std::optional<provision::Located>&) {})
                         : provision::require(tool).transform([](const provision::Located&) {});
        if (!found) {
            return forward_error(found);
        }
    }
    if (uses(ResolvedPackage::Kind::SCons)) {
        return provision::scons_command().transform([](const std::vector<std::string>&) {});
    }
    return {};
}

Result<int> cmd_fetch(const Matches& m) {
    return load_project().and_then([&](const Project& project) {
        const auto triple = m.value("target");
        // Every feature, and every platform unless one is named, so any build cx.lock allows finds its sources.
        ResolveOptions options;
        options.locked = m.flag("locked");
        options.platform = triple;
        options.all_platforms = !triple;
        options.features.all_features = true;
        options.check_links = false;
        auto resolved =
            project.workspace
                ? resolve(workspace_root_manifest(*project.workspace, {.features = {.all_features = true}}), options)
                : resolve(*project.package, options);
        return std::move(resolved).and_then([&](const Resolution& resolution) -> Result<int> {
            if (m.flag("tools")) {
                if (auto tools = fetch_tools(resolution, triple); !tools) {
                    return forward_error(tools);
                }
            }
            // Their package managers download and install them for one profile, while configuring.
            std::string external;
            std::size_t count = 0;
            for (const auto& p : resolution.packages) {
                using Kind = ResolvedPackage::Kind;
                if (p.kind == Kind::Vcpkg || p.kind == Kind::Conan || p.kind == Kind::Xmake) {
                    external += std::format("{}`{}`", external.empty() ? "" : ", ", p.name);
                }
                const auto source = p.declaration.kind;
                count += source == Dependency::Kind::Registry || source == Dependency::Kind::Git ? 1 : 0;
            }
            if (!external.empty()) {
                term::note(std::format("vcpkg, Conan and xmake install their packages during the first build, which "
                                       "needs the network: {}",
                                       external));
            }
            if (const auto vendor = config::current().vendor_dir()) {
                term::status("Finished", "{} package{} in the vendor directory `{}`; nothing to download", count,
                             count == 1 ? " is" : "s are", vendor->string());
            } else {
                term::status("Fetched", "{} package{} for {}", count, count == 1 ? "" : "s",
                             triple ? std::format("`{}`", *triple) : std::string{"every platform"});
            }
            return 0;
        });
    });
}

// --- package / publish / yank ---------------------------------------------

/// Unpacks the archive and builds it as a dependent would: against the registry, without
/// dev-dependencies (they are not part of a registry package's dependencies). `staging`: the
/// members published before it in the same run, which the registry doesn't have yet.
Result<void> verify_package(const Manifest& manifest, const registry::PackageArchive& archive,
                            const std::shared_ptr<const registry::Staging>& staging) {
    const auto dir =
        archive.path.parent_path() / std::format("{}-{}", package_file_name(manifest.name), manifest.version);
    term::status("Verifying", "{} v{} ({})", manifest.name, manifest.version, archive.path.string());
    return fs::remove_all(dir)
        .and_then([&](std::uintmax_t) { return fs::create_directories(dir); })
        .and_then([&] {
            return fs::read_file(archive.path)
                .and_then([&](const std::string& bytes) {
                    return archive::extract_tar_gz(
                        bytes, dir, {.strip_components = 1, .limits = config::current().archive_limits()});
                })
                .transform_error(context(std::format("could not unpack `{}`", archive.path.string())));
        })
        .and_then([&] { return load_manifest(dir); })
        .and_then([&](Manifest unpacked) {
            unpacked.dev_dependencies.clear();
            BuildOptions options;
            options.resolve.staging = staging;
            return build(unpacked, options).transform([](const BuildResult&) {});
        })
        .transform_error(context(std::format("the package `{}` v{} does not build on its own (use `--no-verify` "
                                             "to skip this check)",
                                             manifest.name, manifest.version)));
}

Result<registry::PackageArchive> make_package(const Project& project, const Manifest& manifest, bool verify,
                                              const std::shared_ptr<const registry::Staging>& staging = nullptr) {
    term::status("Packaging", "{} v{} ({})", manifest.name, manifest.version, manifest.root.string());
    // An older cx would pick this version and then fail on keys it doesn't know.
    if (const auto [needed, key] = needed_cx_version(manifest); manifest.cx_version && *manifest.cx_version < needed) {
        term::warn(std::format("`package.cx-version` is \"{}\", but `{}` needs cx {}; set `cx-version = \"{}\"` in "
                               "[package]",
                               cx_version_text(*manifest.cx_version), key, cx_version_text(needed),
                               cx_version_text(needed)));
    }
    // A workspace member's archive goes to the workspace's target/.
    return registry::build_archive(manifest, project.root_manifest().target_dir())
        .and_then([&](registry::PackageArchive archive) -> Result<registry::PackageArchive> {
            if (!verify) {
                return archive;
            }
            return verify_package(manifest, archive, staging).transform([&] { return std::move(archive); });
        })
        .transform([](registry::PackageArchive archive) {
            term::status("Packaged", "{} files, {:.1f} KiB ({})", archive.files,
                         static_cast<double>(archive.bytes.size()) / 1024.0, archive.path.string());
            return archive;
        });
}

// --- semver-check ---------------------------------------------

Result<registry::Index> target_index(const Matches& m);

/// What comparing a package with its baseline found.
struct SemverOutcome {
    Version baseline;
    std::vector<semver_check::Change> changes;
    semver_check::Verdict verdict;
    bool abi_matters = false;
    /** The package's own headers don't compile, so nothing was compared: the only failure that is its fault. */
    std::optional<Error> broken_headers = std::nullopt;
};

/// Builds a shared library for `abidiff`: the package at `manifest`, debug profile.
Result<path> shared_library_of(const Manifest& manifest) {
    return build(manifest, {}).and_then([&](const BuildResult& result) -> Result<path> {
        for (const auto& file :
             {"lib" + manifest.name + ".so", "lib" + manifest.name + ".dylib", manifest.name + ".dll"}) {
            if (fs::is_regular_file(result.output_dir / file)) {
                return result.output_dir / file;
            }
        }
        return fail("building `{}` v{} made no shared library", manifest.name, manifest.version);
    });
}

/// libabigail's comparison of the built shared libraries, when `abidiff` is installed.
Result<std::optional<semver_check::Change>> compare_abi(const Manifest& current, const path& baseline_dir,
                                                        const path& work_dir) {
    const auto abidiff = process::find_program("abidiff");
    if (!abidiff) {
        term::note("`abidiff` (libabigail) is not installed, so the shared libraries' ABI is not compared");
        return std::optional<semver_check::Change>{};
    }
    // A copy, so building it leaves the cached sources alone.
    const auto copy = work_dir / "src";
    (void)fs::remove_all(copy);
    std::error_code ec;
    std::filesystem::copy(baseline_dir, copy, std::filesystem::copy_options::recursive, ec);
    if (ec) {
        return fail("could not copy `{}`: {}", baseline_dir.string(), ec.message());
    }
    return load_manifest(copy)
        .and_then([](const Manifest& m) { return shared_library_of(m); })
        .and_then([&](const path& old_lib) {
            return shared_library_of(current).and_then([&](const path& new_lib) {
                return process::run({abidiff->string(), old_lib.string(), new_lib.string()}, {.capture_stdout = true})
                    .and_then([&](const process::Output& out) -> Result<std::optional<semver_check::Change>> {
                        auto level = semver_check::abidiff_level(out.exit_code, out.stdout_text);
                        if (!level) {
                            return forward_error(level);
                        }
                        if (!*level) {
                            return std::optional<semver_check::Change>{};
                        }
                        const auto summary = semver_check::abidiff_summary(out.stdout_text);
                        return std::optional{semver_check::Change{
                            .level = **level,
                            .what = "changed",
                            .text = std::format("the shared library (abidiff: {}; `abidiff {} {}` shows the details)",
                                                summary.empty() ? "changes" : summary, old_lib.string(),
                                                new_lib.string()),
                            .file = ""}};
                    });
            });
        });
}

/// Compares `manifest` with the newest older version in `index` (or `baseline`); nullopt
/// when there is nothing to compare with.
Result<std::optional<SemverOutcome>> semver_compare(const Manifest& manifest, registry::Index& index,
                                                    const std::optional<std::string>& baseline, const path& target_dir,
                                                    const Resolution& res) {
    auto current = Version::parse(manifest.version);
    if (!current) {
        return forward_error(current);
    }
    auto published = index.versions(manifest.name);
    if (!published) {
        return forward_error(published);
    }
    const registry::IndexVersion* chosen = nullptr;
    for (const auto& v : **published) {
        if (baseline) {
            if (v.version.to_string() == *baseline) {
                chosen = &v;
            }
        } else if (v.version < *current && !v.yanked && v.cx_package &&
                   (!v.version.is_prerelease() || current->is_prerelease())) {
            chosen = &v; // oldest first: the last one is the newest
        }
    }
    if (baseline && chosen == nullptr) {
        return fail("`{}` v{} is not in the registry at `{}`", manifest.name, *baseline, index.url());
    }
    if (chosen == nullptr) {
        return std::optional<SemverOutcome>{};
    }
    term::status("Checking", "the API of `{}` v{} against v{}", manifest.name, manifest.version, chosen->version);
    auto baseline_dir = index.fetch(manifest.name, *chosen);
    if (!baseline_dir) {
        return forward_error(baseline_dir);
    }
    auto baseline_manifest = load_manifest(*baseline_dir);
    if (!baseline_manifest) {
        return forward_error(baseline_manifest);
    }
    // What the headers need: the dependencies as this project resolves them.
    auto toolchain = resolve_toolchain(manifest, config::current(), std::nullopt, compilers::Fetch::Ignore);
    std::optional<path> compiler;
    if (toolchain) {
        compiler = manifest.language == Language::C ? toolchain->cc : toolchain->cxx;
        if (toolchain->managed && toolchain->managed->family == compilers::Family::Clang) {
            compiler = compilers::program(*toolchain->managed, manifest.language == Language::C ? "clang" : "clang++");
        }
    }
    auto clang = semver_check::find_clang(manifest.language, compiler);
    if (!clang) {
        return forward_error(clang);
    }
    for (const auto& pattern : semver_check::unmatched_excludes(manifest)) {
        term::warn(std::format("`semver-check-exclude` lists `{}`, but no header matches it", pattern));
    }
    semver_check::HeaderSetup setup{.clang = *clang, .exclude = manifest.metadata_cx.semver_check_exclude};
    std::vector<path> native_dirs; // cx packages' include/, which is what their users get
    std::vector<std::string> current_features = res.root_features;
    bool imports_std = false; // a dependency's modules import `std`
    for (const auto& p : res.packages) {
        if (p.name == manifest.name) {
            current_features = p.features;
            continue;
        }
        if (!p.source_dir.empty()) {
            // A guess for the others: CMake is only asked when it isn't enough.
            setup.include_dirs.push_back(fs::is_directory(p.source_dir / "include") ||
                                                 p.kind == ResolvedPackage::Kind::Native
                                             ? p.source_dir / "include"
                                             : p.source_dir);
        }
        if (p.kind == ResolvedPackage::Kind::Native) {
            native_dirs.push_back(p.source_dir / "include");
            setup.export_headers.push_back(p.name);
            if (p.manifest) {
                // Compiled only when the package's own modules import them.
                if (auto layout = scan_layout(*p.manifest)) {
                    add_optional_module_units(*layout, *p.manifest, p.features);
                    for (const auto& unit : layout->module_units) {
                        setup.module_sources.push_back({.file = unit, .include_dir = p.source_dir / "src"});
                    }
                    imports_std = imports_std || (p.manifest->import_std && !layout->module_units.empty());
                }
            }
        }
        for (const auto& f : p.features) {
            setup.defines.push_back(std::format("-D{}=1", feature_macro(p.name, f)));
        }
    }
    // The baseline's default features (the ones that are features, not dependencies).
    std::vector<std::string> baseline_features;
    if (const auto defaults = baseline_manifest->features.find("default");
        defaults != baseline_manifest->features.end()) {
        for (const auto& item : defaults->second) {
            if (baseline_manifest->features.contains(item)) {
                baseline_features.push_back(item);
            }
        }
    }
    const auto work = target_dir / "semver-check";
    // `import std`: the BMIs Clang needs, for each version's own standard. Without them nothing can be compared.
    using StdModules = std::vector<std::pair<std::string, path>>;
    const auto std_modules = [&](const Manifest& version) -> Result<StdModules> {
        if (!version.import_std && !imports_std) {
            return StdModules{};
        }
        std::vector<std::string> flags;
        for (const auto& define : version.build.defines) {
            flags.push_back("-D" + define);
        }
        return std_module::ensure_for(*clang, version.public_standard(), flags)
            .transform([](std_module::Built built) { return std::move(built.bmis); })
            .transform_error(context(std::format("could not prepare `import std` for the API check of `{}` v{}",
                                                 version.name, version.version)));
    };
    auto baseline_std = std_modules(*baseline_manifest);
    if (!baseline_std) {
        return forward_error(baseline_std);
    }
    auto current_std = std_modules(manifest);
    if (!current_std) {
        return forward_error(current_std);
    }
    const auto extract_both = [&] {
        auto baseline_setup = setup;
        baseline_setup.std_modules = *baseline_std;
        auto current_setup = setup;
        current_setup.std_modules = *current_std;
        return std::pair{semver_check::extract(*baseline_manifest, baseline_features, baseline_setup,
                                               work / chosen->version.to_string()),
                         semver_check::extract(manifest, current_features, current_setup, work / manifest.version)};
    };
    auto apis = extract_both();
    std::string no_usage; // why CMake couldn't say what the dependencies export
    if ((!apis.first || !apis.second) &&
        std::ranges::any_of(res.packages, [](const auto& p) { return p.kind != ResolvedPackage::Kind::Native; })) {
        // A header may need one of a dependency (or dev-dependency) that keeps them elsewhere, as googletest.
        auto usage = toolchain ? dependency_usage(res, *toolchain, work / "dependencies")
                               : Result<std::map<std::string, cmake_external::Usage>>{forward_error(toolchain)};
        if (usage) {
            setup.include_dirs = native_dirs;
            for (const auto& [name, used] : *usage) {
                for (const auto& include : used.includes) {
                    setup.include_dirs.push_back(include.dir);
                }
                for (const auto& define : used.defines) {
                    setup.defines.push_back("-D" + define);
                }
            }
            apis = extract_both();
        } else {
            no_usage = std::format("\n  (the dependencies' include directories are only guessed: {})",
                                   usage.error().message());
        }
    }
    auto& [before, after] = apis;
    if (!after) {
        SemverOutcome broken;
        broken.baseline = chosen->version;
        broken.broken_headers =
            Error{std::format("{}{}\n  help: fix it, or leave a header out of the check with\n"
                              "        `[package.metadata.cx] semver-check-exclude = [\"include/<header>\"]`",
                              after.error().message(), no_usage)};
        return std::optional{std::move(broken)};
    }
    return std::move(before)
        .transform([&](const semver_check::Api& baseline_api) { return semver_check::compare(baseline_api, *after); })
        .and_then([&](std::vector<semver_check::Change> changes) -> Result<std::optional<SemverOutcome>> {
            const bool abi_matters = manifest.library_kind != LibraryKind::Static;
            if (abi_matters) {
                auto abi = compare_abi(manifest, *baseline_dir, work / chosen->version.to_string());
                if (!abi) {
                    term::warn(std::format("the shared libraries' ABI was not compared: {}", abi.error().message()));
                } else if (*abi) {
                    changes.push_back(**abi);
                }
            }
            auto verdict = semver_check::judge(manifest.name, chosen->version, *current, changes, abi_matters);
            return std::optional{SemverOutcome{.baseline = chosen->version,
                                               .changes = std::move(changes),
                                               .verdict = std::move(verdict),
                                               .abi_matters = abi_matters}};
        });
}

/// `cx package` and `cx publish`: refuses a version whose API changes need a
/// bigger version bump, and headers that don't compile. A check that can't run for another
/// reason (no Clang, offline, a baseline that doesn't compile) is a warning.
Result<void> check_semver(const Matches& m, const Manifest& manifest, registry::Index& index, const path& target_dir) {
    if (m.flag("no-semver-check")) {
        return {};
    }
    const auto skipped = [](const Error& error) {
        term::warn(std::format("the API was not compared with the last published version: {}", error.message()));
        return Result<void>{};
    };
    auto res = resolve_project();
    if (!res) {
        return skipped(res.error());
    }
    auto outcome = semver_compare(manifest, index, std::nullopt, target_dir, *res);
    if (!outcome) {
        return skipped(outcome.error());
    }
    if (!*outcome) {
        return {};
    }
    const auto& o = **outcome;
    if (o.broken_headers) {
        return fail("{}\n  (or skip this check with `--no-semver-check`)", o.broken_headers->message());
    }
    if (!o.verdict.ok) {
        return fail("{}\n  (or skip this check with `--no-semver-check`)", o.verdict.message);
    }
    term::status("Checked", "{} API change{} since v{} ({} release needed)", o.changes.size(),
                 o.changes.size() == 1 ? "" : "s", o.baseline, o.verdict.needed);
    return {};
}

Result<int> cmd_semver_check(const Matches& m) {
    return load_project().and_then([&](const Project& project) -> Result<int> {
        auto current = current_package(project, "semver-check");
        if (!current) {
            return forward_error(current);
        }
        const Manifest& manifest = *current;
        return target_index(m)
            .and_then([&](registry::Index index) {
                return resolve_project().and_then([&](const Resolution& res) {
                    return semver_compare(manifest, index, m.value("baseline"), project.root_manifest().target_dir(),
                                          res);
                });
            })
            .and_then([&](const std::optional<SemverOutcome>& outcome) -> Result<int> {
                if (!outcome) {
                    term::status("Checked", "`{}` has no published version older than v{}: nothing to compare",
                                 manifest.name, manifest.version);
                    return 0;
                }
                if (outcome->broken_headers) {
                    return std::unexpected(*outcome->broken_headers);
                }
                for (const auto& line : semver_check::describe(outcome->changes, outcome->abi_matters)) {
                    std::println("{}", line);
                }
                std::fflush(stdout);
                if (!outcome->verdict.ok) {
                    return fail("{}\n  {}", outcome->verdict.headline, outcome->verdict.help);
                }
                term::status("Checked", "{} API change{} since v{}: {} release needed, and v{} is fine",
                             outcome->changes.size(), outcome->changes.size() == 1 ? "" : "s", outcome->baseline,
                             outcome->verdict.needed, manifest.version);
                return 0;
            });
    });
}

/// What `cx package` and `cx publish` work on: the current package, or the members that `-p` (repeatable)
/// or `--workspace` choose, each after the members it depends on.
struct PackageSelection {
    std::vector<Manifest> packages = {};
    /** Chosen with `-p` or `--workspace`: versions the registry has are skipped, not an error. */
    bool members = false;
};

Result<PackageSelection> select_packages(const Matches& m, const Project& project, std::string_view command) {
    const auto names = m.values("package");
    const bool all = m.flag("workspace");
    if (names.empty() && !all) {
        if (!project.package) {
            return fail("`cx {}` works on one package, and `{}` is a virtual workspace; run it in a member's "
                        "directory, or choose members with `-p <NAME>` or `--workspace`",
                        command, project.workspace->root.string());
        }
        return PackageSelection{.packages = {*project.package}};
    }
    if (!names.empty() && all) {
        return fail_kind(ErrorKind::Usage, "use either `-p <NAME>` or `--workspace`, not both");
    }
    if (!project.workspace) {
        for (const auto& name : names) {
            if (name != project.package->name) {
                return fail("`-p {}`: this is the package `{}`, not a workspace", name, project.package->name);
            }
        }
        return PackageSelection{.packages = {*project.package}, .members = true};
    }
    std::vector<Manifest> chosen;
    for (const auto& member : project.workspace->members) {
        if (all && !member.publish) {
            term::note(std::format("skipping `{}`, which has `publish = false`", member.name));
        } else if (all || std::ranges::contains(names, member.name)) {
            chosen.push_back(member);
        }
    }
    for (const auto& name : names) {
        if (project.workspace->find(name) == nullptr) {
            std::string available;
            for (const auto& member : project.workspace->members) {
                available += (available.empty() ? "" : ", ") + member.name;
            }
            return fail("`{}` is not a member of the workspace (members: {})", name, available);
        }
    }
    return registry::publish_order(chosen).transform([&](const std::vector<std::size_t>& order) {
        PackageSelection selection{.members = true};
        for (const auto i : order) {
            selection.packages.push_back(std::move(chosen[i]));
        }
        return selection;
    });
}

/// An index with no packages, which stands in for the registry when none is configured: members packaged
/// together still find each other.
Result<std::string> empty_index(const path& target_dir) {
    const auto dir = target_dir / "package" / ".no-registry";
    return fs::write_if_changed(dir / "config.toml", "dl = \"archives/{name}-{version}.tar.gz\"\n")
        .transform([&](auto) { return dir.string(); });
}

/// The members packaged so far, as the registry will have them.
class StagedMembers {
public:
    StagedMembers(path target_dir, std::string url) : dir_{std::move(target_dir) / "package" / ".staged"} {
        staging_.url = std::move(url);
    }

    /// Adds a member's archive, unpacked next to the archives (its verification build has its own copy).
    Result<void> add(const Manifest& manifest, const registry::PackageArchive& archive, registry::IndexVersion entry) {
        const auto dir = dir_ / std::format("{}-{}", package_file_name(manifest.name), manifest.version);
        return fs::remove_all(dir)
            .and_then([&](std::uintmax_t) { return fs::create_directories(dir); })
            .and_then([&] {
                return archive::extract_tar_gz(archive.bytes, dir,
                                               {.strip_components = 1, .limits = config::current().archive_limits()});
            })
            .transform([&] { add(manifest.name, std::move(entry), dir); });
    }

    /// Adds a version whose sources are at `dir`.
    void add(const std::string& name, registry::IndexVersion entry, path dir) {
        staging_.packages.push_back({.name = name, .version = std::move(entry), .dir = std::move(dir)});
    }

    [[nodiscard]] std::shared_ptr<const registry::Staging> snapshot() const {
        return staging_.packages.empty() ? nullptr : std::make_shared<const registry::Staging>(staging_);
    }

private:
    path dir_;
    registry::Staging staging_;
};

/// Whether a package after `packages[i]` depends on it, so that its verification build needs it.
bool needed_later(const std::vector<Manifest>& packages, std::size_t i) {
    return std::ranges::any_of(packages | std::views::drop(i + 1), [&](const Manifest& later) {
        return std::ranges::contains(later.dependencies, packages[i].name, &Dependency::name) ||
               std::ranges::contains(later.build_dependencies, packages[i].name, &Dependency::name);
    });
}

Result<int> cmd_package(const Matches& m) {
    return load_project().and_then([&](const Project& project) -> Result<int> {
        auto selection = select_packages(m, project, "package");
        if (!selection) {
            return forward_error(selection);
        }
        const auto& packages = selection->packages;
        if (m.flag("list")) {
            for (const auto& manifest : packages) {
                auto files = registry::package_files(manifest);
                if (!files) {
                    return forward_error(files);
                }
                // Several packages: each file below the directory it has in its archive.
                const auto prefix = packages.size() > 1
                                        ? std::format("{}-{}/", package_file_name(manifest.name), manifest.version)
                                        : std::string{};
                for (const auto& file : *files) {
                    std::println("{}{}", prefix, file);
                }
            }
            return 0;
        }
        const auto target_dir = project.root_manifest().target_dir();
        const bool verify = !m.flag("no-verify");
        const auto url = registry::registry_url(std::nullopt);
        // Against the default registry's versions, if there is one.
        std::optional<registry::Index> index;
        if (!m.flag("no-semver-check")) {
            auto opened =
                url ? discover::open_index(*url, std::nullopt) : Result<registry::Index>{std::unexpected(url.error())};
            if (opened) {
                index = std::move(*opened);
            } else {
                term::note("no registry to compare the API with; set `CX_REGISTRY` or `registries.default`");
            }
        }
        auto staging_url = url ? Result<std::string>{*url} : empty_index(target_dir);
        if (!staging_url) {
            return forward_error(staging_url);
        }
        StagedMembers staged{target_dir, *staging_url};
        for (std::size_t i = 0; i < packages.size(); ++i) {
            const auto& manifest = packages[i];
            if (index) {
                if (auto checked = check_semver(m, manifest, *index, target_dir); !checked) {
                    return forward_error(checked);
                }
            }
            auto archive = make_package(project, manifest, verify, staged.snapshot());
            if (!archive) {
                return forward_error(archive);
            }
            if (verify && needed_later(packages, i)) {
                // Packaging alone allows git and path dependencies, which an index can't hold: such a
                // member isn't laid over the registry, and publishing refuses it.
                auto entry =
                    registry::make_index_entry(manifest, archive->checksum, "", [](const std::optional<std::string>&) {
                        return Result<std::string>{""};
                    });
                if (entry) {
                    if (auto added = staged.add(manifest, *archive, std::move(*entry)); !added) {
                        return forward_error(added);
                    }
                }
            }
        }
        return 0;
    });
}

/// With `--sign-key`, signs a package file of a static index again after an edit.
Result<void> resign(const Matches& m, const registry::Index& index, const std::string& name) {
    const auto key_file = m.value("sign-key");
    if (!key_file || index.local_root().empty()) {
        return {};
    }
    return read_secret_key(*key_file).and_then([&](const signing::SecretKey& key) {
        std::vector<std::string> files{registry::index_path(name)};
        // publish and yank also changed the search list.
        if (const std::string search{registry::kSearchFile}; fs::exists(index.local_root() / search)) {
            files.push_back(search);
        }
        return sign_changed(index.local_root(), files, key);
    });
}

/// The index `publish` and `yank` write to: `--index <DIR>` (a local checkout of a
/// static registry), else the registry named by `--registry` (default: the default one).
Result<registry::Index> target_index(const Matches& m) {
    const auto registry = m.value("registry");
    if (const auto dir = m.value("index")) {
        return registry::Index::open(*dir, registry);
    }
    return registry::registry_url(registry).and_then(
        [&](const std::string& url) { return discover::open_index(url, registry); });
}

/// Says which `package.cx-version` the index entry gets when the manifest sets none.
void warn_cx_version(const Manifest& manifest, const registry::IndexVersion& entry) {
    if (!manifest.cx_version) {
        term::warn(std::format("`package.cx-version` is not set; the index entry says cx {0} (the newest key this "
                               "cx.toml uses); add `cx-version = \"{0}\"` to [package] to choose it yourself",
                               *entry.cx_version));
    }
}

/// `cx publish --binaries <DIR>`: `cx dist`'s archives of this version, checked against the package's programs.
Result<std::pair<std::vector<registry::IndexBinary>, std::vector<registry::BinaryArchive>>>
prebuilt_binaries(const Project& project, const Manifest& manifest, const std::string& dir) {
    auto layout = scan_layout(manifest);
    if (!layout) {
        return forward_error(layout);
    }
    std::vector<std::string> bins;
    for (const auto* target : layout->of(Target::Kind::Bin)) {
        bins.push_back(target->name);
    }
    if (bins.empty()) {
        return fail("`--binaries`: `{}` has no programs", manifest.name);
    }
    const path from = path{dir}.is_absolute() ? path{dir} : project.root_manifest().root / dir;
    const auto manifest_name =
        manifest.dist && manifest.dist->manifest ? *manifest.dist->manifest : std::string{dist::kManifestFile};
    return registry::dist_binaries(from, manifest.name, manifest.version, bins, manifest_name);
}

/// A package that passed every check, ready to upload.
struct ReadyPackage {
    Manifest manifest;
    registry::PackageArchive archive;
    registry::IndexVersion entry;
};

/// Uploads one package. `trusted` is the token from trusted publishing, if there is one.
Result<void> upload_package(const Matches& m, const registry::Index& index, ReadyPackage& ready,
                            const std::optional<std::string>& trusted) {
    const auto& manifest = ready.manifest;
    term::status("Uploading", "{} v{} to `{}`", manifest.name, manifest.version, index.url());
    Result<void> published;
    if (!index.local_root().empty()) {
        // An `api` registry records the time itself; a static index gets it from here.
        ready.entry.published = time::system_now();
        published = registry::publish_static(index, manifest.name, ready.archive, ready.entry).and_then([&] {
            return resign(m, index, manifest.name);
        });
    } else if (index.api()) {
        published = registry::publish_api(index, manifest.name, ready.archive, ready.entry, trusted);
    } else {
        published = fail("the registry at `{}` is static (its config.toml has no `api`); publish into a local "
                         "checkout of it with `cx publish --index <DIR>`, and commit the change there",
                         index.url());
    }
    return published.transform([&] { term::status("Published", "{} v{}", manifest.name, manifest.version); });
}

/// Leaves out the packages whose version the registry has: a note for members chosen with `-p` or
/// `--workspace`, so the command can be repeated after a failure, else an error.
Result<std::vector<Manifest>> without_published(const PackageSelection& selection, registry::Index& index) {
    std::vector<Manifest> out;
    for (const auto& manifest : selection.packages) {
        auto existing = index.refresh(manifest.name);
        if (!existing) {
            return forward_error(existing);
        }
        if (!registry::has_version(**existing, manifest.version)) {
            out.push_back(manifest);
        } else if (selection.members) {
            term::note(
                std::format("skipping `{}` v{}, which is already in the registry", manifest.name, manifest.version));
        } else {
            return fail("`{}` v{} is already in the registry at `{}`; versions can't be replaced, so bump "
                        "`package.version` in cx.toml",
                        manifest.name, manifest.version, index.url());
        }
    }
    return out;
}

Result<int> cmd_publish(const Matches& m) {
    return load_project().and_then([&](const Project& project) -> Result<int> {
        auto selection = select_packages(m, project, "publish");
        if (!selection) {
            return forward_error(selection);
        }
        const auto binaries = m.value("binaries");
        if (binaries && (m.flag("workspace") || selection->packages.size() > 1)) {
            return fail_kind(ErrorKind::Usage, "`--binaries` belongs to one package; publish that member on its own "
                                               "with `-p <NAME> --binaries <DIR>`");
        }
        for (const auto& manifest : selection->packages) {
            if (!manifest.publish) {
                return fail("`{}` has `publish = false` in its cx.toml; remove it to publish the package",
                            manifest.name);
            }
            if (auto checked = registry::check_publishable(manifest); !checked) {
                return forward_error(checked);
            }
        }
        const auto registry = m.value("registry");
        const auto target_dir = project.root_manifest().target_dir();
        const bool verify = !m.flag("no-verify");
        const bool dry_run = m.flag("dry-run");
        // `--dry-run` without any registry still checks everything that doesn't need one. Nobody chose the
        // public index, so a dry run doesn't fail when it can't be reached either.
        const bool default_registry = !registry && !m.value("index");
        const bool public_index = default_registry && config::current().uses_public_index();
        std::string registry_problem = "no registry is configured";
        std::optional<registry::Index> index;
        if (!dry_run || !default_registry || registry::registry_url(std::nullopt)) {
            auto opened = target_index(m);
            if (opened) {
                index = std::move(*opened);
            } else if (dry_run && public_index) {
                registry_problem = std::format("the public index can't be used ({})", opened.error().message());
            } else {
                return forward_error(opened);
            }
        }
        const bool without_registry = !index;

        std::string target_url; // where dependencies must come from
        std::string staging_url;
        std::vector<Manifest> packages;
        // Without a registry, every registry counts as the right one; git and path dependencies are still refused.
        std::function<Result<std::string>(const std::optional<std::string>&)> url_of =
            [](const std::optional<std::string>&) { return Result<std::string>{""}; };
        if (without_registry) {
            packages = selection->packages;
            auto url = empty_index(target_dir);
            if (!url) {
                return forward_error(url);
            }
            staging_url = std::move(*url);
        } else {
            // Dependencies must come from the registry the package goes to. With `--index`,
            // that is the configured registry the directory is a checkout of.
            const auto configured = registry::registry_url(registry);
            target_url = m.value("index") && !configured ? index->url() : configured.value_or(index->url());
            staging_url = target_url;
            url_of = registry::registry_url;
            auto remaining = without_published(*selection, *index);
            if (!remaining) {
                return forward_error(remaining);
            }
            packages = std::move(*remaining);
            if (packages.empty()) {
                term::status("Finished", "nothing to publish: every chosen version is in the registry");
                return 0;
            }
        }

        // Fail on dependencies a registry can't hold before building anything.
        StagedMembers staged{target_dir, staging_url};
        if (selection->members && project.workspace) {
            std::vector<std::string> names;
            for (const auto& manifest : packages) {
                names.push_back(manifest.name);
            }
            const auto published = [&](const std::string& name) -> Result<std::vector<Version>> {
                if (!index) {
                    return std::vector<Version>{};
                }
                return index->refresh(name).transform([](const std::vector<registry::IndexVersion>* versions) {
                    std::vector<Version> out;
                    for (const auto& v : *versions) {
                        if (!v.yanked) {
                            out.push_back(v.version);
                        }
                    }
                    return out;
                });
            };
            for (const auto& manifest : packages) {
                auto checked =
                    registry::check_member_dependencies(manifest, project.workspace->members, names, published);
                if (!checked) {
                    return forward_error(checked);
                }
            }
            // `--index` is a checkout: members published into it earlier may not be in the registry itself yet.
            if (index && verify && index->url() != staging_url) {
                for (const auto& member : project.workspace->members) {
                    auto versions = index->refresh(member.name);
                    if (!versions || std::ranges::contains(names, member.name)) {
                        continue;
                    }
                    for (const auto& v : **versions) {
                        if (v.version.to_string() != member.version) {
                            continue;
                        }
                        auto dir = index->fetch(member.name, v);
                        if (!dir) {
                            return forward_error(dir);
                        }
                        staged.add(member.name, v, std::move(*dir));
                    }
                }
            }
        }
        for (const auto& manifest : packages) {
            if (auto checked = registry::make_index_entry(manifest, "", target_url, url_of); !checked) {
                return forward_error(checked);
            }
        }

        // Everything is packaged, checked and built before the first upload.
        std::vector<ReadyPackage> ready;
        for (std::size_t i = 0; i < packages.size(); ++i) {
            const auto& manifest = packages[i];
            if (index) {
                if (auto checked = check_semver(m, manifest, *index, target_dir); !checked) {
                    return forward_error(checked);
                }
            }
            auto archive = make_package(project, manifest, verify, staged.snapshot());
            if (!archive) {
                return forward_error(archive);
            }
            auto entry = registry::make_index_entry(manifest, archive->checksum, target_url, url_of);
            if (!entry) {
                return forward_error(entry);
            }
            warn_cx_version(manifest, *entry);
            if (verify && needed_later(packages, i)) {
                if (auto added = staged.add(manifest, *archive, *entry); !added) {
                    return forward_error(added);
                }
            }
            // `--binaries`: `cx dist`'s archives of this version go along, for `cx install` and `cx x`.
            if (binaries) {
                auto built = prebuilt_binaries(project, manifest, *binaries);
                if (!built) {
                    return forward_error(built);
                }
                entry->binaries = std::move(built->first);
                archive->binaries = std::move(built->second);
                term::status("Including", "prebuilt binaries for {} platform{}", entry->binaries.size(),
                             entry->binaries.size() == 1 ? "" : "s");
            }
            ready.push_back({.manifest = manifest, .archive = std::move(*archive), .entry = std::move(*entry)});
        }
        if (without_registry) {
            term::warn(std::format("{}: the version, the dependencies' registry and the API were not checked",
                                   registry_problem));
        }
        if (dry_run) {
            term::warn("aborting the upload because of --dry-run");
            return 0;
        }

        // From CI: trade its identity for a short-lived token, else the usual providers.
        std::optional<std::string> trusted;
        if (index->local_root().empty() && index->api() && registry::trusted::enabled(registry)) {
            auto exchanged = registry::trusted::exchange(*index);
            if (exchanged) {
                trusted = std::move(*exchanged);
                term::status("Authorized", "by trusted publishing");
            } else {
                term::note(std::format("trusted publishing: {}; using the registry's credential providers instead",
                                       exchanged.error().message()));
            }
        }
        std::string done;
        for (auto& package : ready) {
            if (auto uploaded = upload_package(m, *index, package, trusted); !uploaded) {
                if (done.empty()) {
                    return forward_error(uploaded);
                }
                return std::unexpected(std::move(uploaded).error().with_context(std::format(
                    "`{}` was not published ({} already {}; run the same command again to publish the rest)",
                    package.manifest.name, done, ready.front().manifest.name == done ? "was" : "were")));
            }
            done += (done.empty() ? "" : ", ") + package.manifest.name;
        }
        return 0;
    });
}

Result<int> cmd_yank(const Matches& m) {
    const auto spec = *m.positional(0);
    const auto at = spec.find('@');
    if (at == std::string::npos || at == 0) {
        return fail("give the version to yank as `<NAME>@<VERSION>`, e.g. `cx yank {}@1.0.0`", spec);
    }
    const auto name = spec.substr(0, at);
    const bool undo = m.flag("undo");
    return Version::parse(spec.substr(at + 1)).and_then([&](const Version& version) {
        return target_index(m)
            .and_then([&](const registry::Index& index) {
                return registry::yank(index, name, version, !undo).and_then([&] { return resign(m, index, name); });
            })
            .transform([&] {
                term::status(undo ? "Unyank" : "Yank", "{}@{}", name, version);
                return 0;
            });
    });
}

/// `cx owner list|add|remove <NAME> [OWNER]`.
Result<int> cmd_owner(const Matches& m) {
    const auto action = *m.subcommand();
    const auto name = *m.positional(0);
    const auto owner = m.positional(1).value_or("");
    const auto registry = m.value("registry");
    return registry::registry_url(registry)
        .and_then([&](const std::string& url) { return discover::open_index(url, registry); })
        .and_then([&](const registry::Index& index) -> Result<int> {
            if (action == "list") {
                return registry::list_owners(index, name).transform([](const std::vector<std::string>& owners) {
                    for (const auto& o : owners) {
                        std::println("{}", o);
                    }
                    return 0;
                });
            }
            const bool add = action == "add";
            return registry::change_owners(index, name, {owner}, add).transform([&] {
                term::status("Owner", "{} `{}` {} the owners of `{}`", add ? "added" : "removed", owner,
                             add ? "to" : "from", name);
                return 0;
            });
        });
}

// --- config / login -------------------------------------------------------

std::string trim(std::string text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

/// The file `cx config set/unset` edits: the user file, or with `--project` the
/// project's `.cx/config.toml` (next to cx.toml, else in the current directory).
Result<path> config_file_to_edit(const Matches& m) {
    if (!m.flag("project")) {
        return config::user_dir().transform([](const path& dir) { return dir / "config.toml"; });
    }
    return fs::current_path().transform([](const path& cwd) {
        if (auto existing = config::find_project_file(cwd)) {
            return *existing;
        }
        return find_project_root(cwd).value_or(cwd) / ".cx" / "config.toml";
    });
}

/// "registries.internal" -> ("registries", "internal").
std::pair<std::string, std::string> split_key(const std::string& key) {
    const auto dot = key.find('.');
    return {key.substr(0, dot), key.substr(dot + 1)};
}

Result<int> config_list() {
    for (const auto& item : config::list(config::current())) {
        std::println("{} = {}  {}", item.key, item.value, dim("# " + item.origin));
    }
    return 0;
}

Result<int> config_get(const std::string& key) {
    return config::check_key(key).and_then([&]() -> Result<int> {
        for (const auto& item : config::list(config::current())) {
            if (item.key == key) {
                const auto* entry = config::current().find(key);
                // Values from the files print unquoted; environment values were quoted by list().
                std::println("{}", entry != nullptr && item.origin == entry->origin ? config::display(entry->value)
                                                                                    : trim_quotes(item.value));
                // Say where the registry is really downloaded from (stdout stays the URL).
                if (key.starts_with("registries.") && key.find('.', 11) == std::string::npos) {
                    const auto name = key.substr(11);
                    const auto registry = name == "default" ? std::nullopt : std::optional{name};
                    if (const auto mirror = config::current().mirror(registry)) {
                        term::note(std::format("downloaded from the mirror `{}` (from {}); `{}` comes from {}",
                                               mirror->url, mirror->origin, item.value, item.origin));
                    }
                }
                return 0;
            }
        }
        return fail("`{}` is not set", key);
    });
}

Result<int> config_set(const Matches& m, const std::string& key, const std::string& text) {
    return config::parse_setting(key, text).and_then([&](const toml::Value& value) {
        return config_file_to_edit(m).and_then([&](const path& file) {
            const auto original = fs::exists(file) ? fs::read_file(file) : Result<std::string>{""};
            const auto [section, name] = split_key(key);
            return original
                .and_then([&](const std::string& current) {
                    return upsert_entry(current, section, toml::format_key(name), config::to_toml(value));
                })
                .and_then([&](const std::string& updated) { return fs::write_file(file, updated); })
                .transform([&] {
                    term::status("Updated", "`{}` in `{}`", key, file.string());
                    return 0;
                });
        });
    });
}

Result<int> config_unset(const Matches& m, const std::string& key) {
    return config::check_key(key).and_then([&] { return config_file_to_edit(m); }).and_then([&](const path& file) {
        const auto original = fs::exists(file) ? fs::read_file(file) : Result<std::string>{""};
        return original.and_then([&](const std::string& current) -> Result<int> {
            const auto [section, name] = split_key(key);
            auto updated = remove_entry(current, section, name);
            if (!updated) {
                return fail("`{}` is not set in `{}`", key, file.string());
            }
            return fs::write_file(file, *updated).transform([&] {
                term::status("Removed", "`{}` from `{}`", key, file.string());
                return 0;
            });
        });
    });
}

// --- external tools ---------------------------------------------------------

/// The toolchain of the project around the current directory (an empty manifest outside
/// one), without downloading a compiler: for `cx tools list` and `cx toolchain`.
Result<Toolchain> current_toolchain() {
    auto ctx = load_context(Matches{});
    return resolve_toolchain(ctx ? ctx->root : Manifest{}, config::current(), std::nullopt, compilers::Fetch::Ignore);
}

/// The `compiler` row of `cx tools list`: version, where, and how it was chosen.
struct CompilerRow {
    std::string version = "-";
    std::string where;
    std::string how;
};

CompilerRow compiler_row(const Toolchain& toolchain) {
    CompilerRow row;
    if (toolchain.cxx || toolchain.cc) {
        const auto& program = toolchain.cxx ? *toolchain.cxx : *toolchain.cc;
        const auto& key = toolchain.cxx ? toolchain.cxx_key : toolchain.cc_key;
        row.where = program.string();
        if (toolchain.managed && key == "toolchain.compiler") {
            row.version = toolchain.managed->version;
            row.how = std::format("managed by cx; {}", toolchain.compiler_origin);
        } else {
            row.version = provision::probe_version(program).value_or("?");
            row.how = key == "CC" || key == "CXX" ? std::format("from `{}`", key) : std::format("set by `{}`", key);
        }
        return row;
    }
    if (toolchain.compiler.family == compilers::Family::Msvc) {
        auto vs = compilers::find_visual_studio();
        row.where = vs ? std::format("Visual Studio in `{}`", vs->dir.string()) : vs.error().message();
        row.how = toolchain.compiler_origin;
        return row;
    }
    if (toolchain.compiler.managed()) {
        // Not installed yet (resolve_toolchain with Fetch::Ignore): say what would be downloaded.
        auto releases = compilers::pinned();
        auto have = compilers::installed();
        auto choice = releases && have ? compilers::choose(toolchain.compiler, *have, *releases,
                                                           provision::host_platform().value_or(""))
                                       : Result<compilers::Choice>{fail("no releases")};
        if (choice && choice->download) {
            row.version = choice->download->version;
            row.where = std::format("not downloaded yet: cx downloads it on the next build, or with `cx toolchain "
                                    "install {}`",
                                    toolchain.compiler.text());
        } else {
            row.where = choice ? "" : choice.error().message();
        }
        row.how = toolchain.compiler_origin;
        return row;
    }
#ifdef _WIN32
    if (const auto cxx = default_cxx_compiler()) {
        row.where = cxx->string();
        row.how = "the default (set `toolchain.compiler`, or `CC`/`CXX`, to choose another)";
        return row;
    }
#endif
    row.where = "CMake's default (set `toolchain.compiler`, or `CC`/`CXX`, to choose one)";
    return row;
}

/// Prints what cx runs for each external tool, without downloading anything.
Result<int> tools_list() {
    using term::Style;
    constexpr auto kOut = term::Stream::Out;
    // The compiler first: it comes from the project, the tools from the configuration.
    {
        auto toolchain = current_toolchain();
        CompilerRow row;
        if (toolchain) {
            row = compiler_row(*toolchain);
            prefer_managed_llvm_tools(*toolchain); // what `cx fmt` and `cx lint` would run
        } else {
            row.where = term::paint(toolchain.error().message(), Style::Error, kOut);
        }
        std::println("{}{}{}{}", term::paint_padded("compiler", 14, Style::Literal, kOut),
                     term::paint_padded(row.version, 10, Style::Bold, kOut), row.where,
                     row.how.empty() ? "" : term::paint("  (" + row.how + ")", Style::Dim, kOut));
    }
    for (const auto tool : provision::kTools) {
        const auto name = provision::name(tool);
        auto choice = provision::choose(tool);
        std::string version = "-";
        std::string where;
        std::string how;
        if (!choice) {
            where = term::paint(choice.error().message(), Style::Error, kOut);
        } else if (choice->found) {
            const auto& found = *choice->found;
            version = !found.version.empty() ? found.version : provision::probe_version(found.program).value_or("?");
            where = found.program.string();
            how = found.source == provision::Source::Managed  ? "managed by cx"
                  : found.source == provision::Source::System ? "from PATH"
                                                              : "set by " + choice->setting.origin;
        } else if (choice->download) {
            version = provision::pinned_version(tool);
            where = std::format("not downloaded yet: cx downloads it when it's needed, or with `cx tools install {}`",
                                name);
        } else {
            where = "not used: CMake picks its default generator";
        }
        if (choice && choice->setting.origin != "default" &&
            (!choice->found || choice->found->source != provision::Source::Configured)) {
            how += std::format("{}`tools.{}` is \"{}\" (set by {})", how.empty() ? "" : "; ", name,
                               choice->setting.value, choice->setting.origin);
        }
        std::println("{}{}{}{}", term::paint_padded(name, 14, Style::Literal, kOut),
                     term::paint_padded(version, 10, Style::Bold, kOut), where,
                     how.empty() ? "" : term::paint("  (" + how + ")", Style::Dim, kOut));
    }
    return 0;
}

/// Downloads the pinned releases now, e.g. before working offline.
Result<int> tools_install(const std::optional<std::string>& which) {
    std::vector<provision::Tool> selected;
    if (which) {
        const auto tool = provision::from_name(*which);
        if (!tool) {
            return fail("unknown tool `{}`; cx manages `cmake`, `ninja`, `clang-format`, `clang-tidy`, `doxygen`, "
                        "`python`, `scons`, `conan` and `xmake`",
                        *which);
        }
        selected.push_back(*tool);
    } else {
        for (const auto tool : provision::kDefaultInstall) {
            if (provision::downloadable(tool)) {
                selected.push_back(tool);
            } else {
                term::warn(std::format("cx has no `{}` download for this platform; skipping it", provision::name(tool)));
            }
        }
    }
    for (const auto tool : selected) {
        auto installed = provision::install(tool);
        if (!installed) {
            return forward_error(installed);
        }
        const auto name = provision::name(tool);
        if (!installed->fresh) {
            term::status("Fresh", "{} v{} (`{}`)", name, installed->tool.version,
                         installed->tool.program.parent_path().string());
        }
        // With "auto", a program in PATH still wins over the downloaded copy.
        auto choice = provision::choose(tool);
        if (choice && choice->found && choice->found->source != provision::Source::Managed) {
            term::note(std::format("cx runs `{}` (`tools.{}` is \"{}\"); set `tools.{} = \"managed\"` to use the "
                                   "downloaded copy",
                                   choice->found->program.string(), name, choice->setting.value, name));
        }
    }
    return 0;
}

Result<int> cmd_tools(const Matches& m) {
    const auto action = *m.subcommand();
    if (action == "list") {
        return tools_list();
    }
    return tools_install(m.positional(0));
}

// --- target presets ----------------------------------------------

Result<int> target_list() {
    const auto env = presets::Environment::system(compilers::Fetch::Ignore);
    std::println("{}", bold(std::format("{:<28} {:<10} {}", "TARGET", "SDK", "RUNNER")));
    for (const auto& preset : presets::all()) {
        auto found = presets::settings(preset.triple, {}, env);
        const auto sdk = found ? std::string{"found"} : std::string{"missing"};
        std::println("{} {} {}", term::paint_padded(preset.triple, 28, term::Style::Literal, term::Stream::Out),
                     term::paint_padded(sdk, 10, found ? term::Style::Header : term::Style::Warning, term::Stream::Out),
                     preset.runner);
        std::println("    {}", dim(preset.summary));
        std::println("    {}", dim(found ? "SDK: " + found->sdk : "SDK through " + preset.sdk_hint));
    }
    return 0;
}

Result<int> target_add(const Matches& m) {
    const auto triple = *m.positional(0);
    auto file = fs::current_path().transform([](const path& cwd) {
        if (auto existing = config::find_project_file(cwd)) {
            return *existing;
        }
        return find_project_root(cwd).value_or(cwd) / ".cx" / "config.toml";
    });
    if (!file) {
        return forward_error(file);
    }
    if (config::current().platforms.contains(triple)) {
        return fail("`[target.{}]` is already configured; edit it, or remove it to write the preset again", triple);
    }
    if (auto project = load_project(); project && project->root_manifest().platforms.contains(triple)) {
        return fail("`{}` already has `[target.{}]`, which `.cx/config.toml` would override field by field; edit it "
                    "there instead",
                    project->root_manifest().manifest_path().string(), triple);
    }
    auto settings =
        presets::settings(triple, {.api = m.value("api")}, presets::Environment::system(compilers::Fetch::Download));
    if (!settings) {
        return forward_error(settings);
    }
    auto existing = fs::exists(*file) ? fs::read_file(*file) : Result<std::string>{""};
    if (!existing) {
        return forward_error(existing);
    }
    auto text = *existing;
    if (!text.empty() && text.back() != '\n') {
        text += '\n';
    }
    text += presets::config_section(triple, *settings);
    if (auto parsed = toml::parse(text, file->string()); !parsed) {
        return fail("`{}` wouldn't parse with the preset added ({}); add `[target.{}]` by hand", file->string(),
                    parsed.error().message(), triple);
    }
    return fs::create_directories(file->parent_path())
        .and_then([&] { return fs::write_file(*file, text); })
        .transform([&] {
            term::status("Added", "`[target.{}]` to `{}`", triple, file->string());
            for (const auto& note : settings->notes) {
                term::note(note);
            }
            term::status("Next", "`cx build --target {0}` (or `cx test --target {0}`)", triple);
            return 0;
        });
}

Result<int> cmd_target(const Matches& m) {
    const auto action = *m.subcommand();
    if (action == "add") {
        return target_add(m);
    }
    return target_list();
}

// --- managed compilers -------------------------------------------

/// The spec `cx toolchain install` acts on: the argument, else the project's `toolchain.compiler`.
Result<compilers::Spec> toolchain_spec(const std::optional<std::string>& given, std::string_view action) {
    if (given) {
        return compilers::parse_spec(*given);
    }
    auto toolchain = current_toolchain();
    if (!toolchain) {
        return forward_error(toolchain);
    }
    if (!toolchain->compiler.managed()) {
        return fail("usage: `cx toolchain {} <COMPILER>`, e.g. `clang@22` (this project's `toolchain.compiler` is "
                    "\"{}\", which cx doesn't download)",
                    action, toolchain->compiler.text());
    }
    return toolchain->compiler;
}

Result<int> toolchain_list() {
    using term::Style;
    constexpr auto kOut = term::Stream::Out;
    auto have = compilers::installed();
    auto releases = compilers::pinned();
    if (!have || !releases) {
        return !have ? forward_error(have) : forward_error(releases);
    }
    auto toolchain = current_toolchain();
    const auto platform = provision::host_platform().value_or("");
    std::println("{}", term::paint("Installed:", Style::Header, kOut));
    if (have->empty()) {
        std::println("  {}", term::paint("none", Style::Dim, kOut));
    }
    // A cross compiler or sysroot says what it targets.
    const auto kind = [](bool sysroot, compilers::Family family) {
        return std::string{sysroot ? std::string_view{"sysroot"} : compilers::name(family)};
    };
    const auto target_of = [](const std::string& target) {
        return target.empty() ? std::string{} : std::format(" ({})", target);
    };
    for (const auto& h : *have) {
        const bool used = toolchain && toolchain->managed && toolchain->managed->dir == h.dir;
        std::println("  {}{}{}{}{}", term::paint_padded(kind(h.sysroot, h.family), 8, Style::Literal, kOut),
                     term::paint_padded(h.version, 10, Style::Bold, kOut), h.dir.string(), target_of(h.target),
                     used ? term::paint("  (used by this project)", Style::Dim, kOut) : "");
    }
    std::println("{}", term::paint(std::format("Available for {}:", platform.empty() ? "this platform" : platform),
                                   Style::Header, kOut));
    std::vector<compilers::Release> offered;
    for (const auto& r : *releases) {
        if (r.platform == platform || (r.sysroot && r.platform == "any")) {
            offered.push_back(r);
        }
    }
    std::ranges::sort(offered, [](const compilers::Release& a, const compilers::Release& b) {
        if (a.sysroot != b.sysroot || a.family != b.family || a.target != b.target) {
            return std::tuple{a.sysroot, a.family, a.target} < std::tuple{b.sysroot, b.family, b.target};
        }
        return compilers::older(b.version, a.version);
    });
    for (const auto& r : offered) {
        const bool is_installed = std::ranges::any_of(*have, [&](const compilers::Installed& h) {
            return h.family == r.family && h.version == r.version && h.target == r.target && h.sysroot == r.sysroot;
        });
        const auto command = r.sysroot ? std::format("`cx toolchain install --sysroot {}`", r.target)
                                       : std::format("`cx toolchain install {}@{}{}`", compilers::name(r.family),
                                                     r.version, r.target.empty() ? "" : " --target " + r.target);
        std::println("  {}{}{}{}", term::paint_padded(kind(r.sysroot, r.family), 8, Style::Literal, kOut),
                     term::paint_padded(r.version, 10, Style::Bold, kOut),
                     is_installed ? term::paint("installed", Style::Dim, kOut) : command, target_of(r.target));
    }
    if (std::ranges::none_of(offered, [](const auto& r) { return r.family == compilers::Family::Gcc && !r.sysroot; })) {
        std::println(
            "  {}{}", term::paint_padded("gcc", 8, Style::Literal, kOut),
            term::paint("none yet: install GCC yourself and keep `toolchain.compiler = \"system\"`", Style::Dim, kOut));
    }
    return 0;
}

Result<int> toolchain_install(const std::optional<std::string>& given, const std::optional<std::string>& target,
                              const std::optional<std::string>& sysroot) {
    auto releases = compilers::pinned();
    if (!releases) {
        return forward_error(releases);
    }
    const auto installed = [](const compilers::InstallResult& result) {
        if (!result.fresh) {
            term::status("Fresh", "{} v{} (`{}`)",
                         result.installed.sysroot ? std::string_view{"sysroot"}
                                                  : compilers::name(result.installed.family),
                         result.installed.version, result.installed.dir.string());
        }
        return 0;
    };
    if (sysroot) {
        if (given || target) {
            return fail("`--sysroot` installs a sysroot alone; install the compiler with a separate `cx toolchain "
                        "install`");
        }
        auto choice = compilers::choose_sysroot(*sysroot, {}, *releases);
        if (!choice) {
            return forward_error(choice);
        }
        return compilers::install(*choice->download).transform(installed);
    }
    auto spec = toolchain_spec(given, "install");
    if (!spec) {
        return forward_error(spec);
    }
    if (!spec->managed()) {
        return fail("cx never downloads `{}`; name a managed compiler such as `clang@22`", spec->text());
    }
    // The newest pinned release, even when an older matching one is installed.
    auto choice = compilers::choose(*spec, {}, *releases, provision::host_platform().value_or(""), target.value_or(""));
    if (!choice) {
        return forward_error(choice);
    }
    return compilers::install(*choice->download).transform(installed);
}

Result<int> toolchain_remove(const std::optional<std::string>& given) {
    if (!given) {
        return fail("usage: `cx toolchain remove <COMPILER>`, e.g. `clang@22.1.8` (`cx toolchain list` shows them)");
    }
    auto spec = compilers::parse_spec(*given);
    if (!spec) {
        return forward_error(spec);
    }
    auto have = compilers::installed();
    if (!have) {
        return forward_error(have);
    }
    std::size_t removed = 0;
    for (const auto& h : *have) {
        if (!spec->family || h.family != *spec->family || !compilers::matches(spec->version, h.version)) {
            continue;
        }
        if (auto r = fs::remove_all(h.dir); !r) {
            return forward_error(r);
        }
        term::status("Removed", "{} v{} (`{}`)", compilers::name(h.family), h.version, h.dir.string());
        ++removed;
    }
    if (removed == 0) {
        return fail("no installed compiler matches `{}`; `cx toolchain list` shows them", spec->text());
    }
    return 0;
}

Result<int> cmd_toolchain(const Matches& m) {
    const auto action = *m.subcommand();
    if (action == "list") {
        return toolchain_list();
    }
    if (action == "install") {
        return toolchain_install(m.positional(0), m.value("target"), m.value("sysroot"));
    }
    return toolchain_remove(m.positional(0));
}

/**
 * @brief Runs `cx version`: prints the current package's version, as `uv version` does.
 *
 * In a workspace it prints every selected member's, one `<name> <version>` line each.
 * cx's own version is `cx --version` (or `cx self version`).
 *
 * @param m The parsed arguments (`--short`, `-p`, `--workspace`)
 * @return 0, or an error if there is no project or `--short` would print several versions
 */
Result<int> cmd_version(const Matches& m) {
    return load_context(m)
        .transform_error([](Error e) {
            // Outside a project, the user most likely wanted cx's own version.
            if (e.message().starts_with(std::format("could not find `{}`", kManifestName))) {
                return Error{std::format("{}; `cx version` prints the package's version, `cx --version` prints cx's",
                                         e.message())};
            }
            return e;
        })
        .and_then([&](const Context& ctx) -> Result<int> {
            const auto packages = ctx.packages();
            const bool short_form = m.flag("short");
            if (short_form && packages.size() != 1) {
                return fail("`--short` prints one version, and this selects {} packages; choose one with `-p <NAME>`",
                            packages.size());
            }
            for (const auto* package : packages) {
                if (short_form) {
                    std::println("{}", package->version);
                } else {
                    std::println("{} {}", package->name, package->version);
                }
            }
            return 0;
        });
}

Result<int> cmd_self(const Matches& m) {
    if (*m.subcommand() == "update") {
        return self_update::update({.version = m.positional(0), .dry_run = m.flag("dry-run")});
    }
    // version
    const auto exe = process::current_executable();
    std::println("cx {} ({}{})", kVersion, provision::host_platform().value_or("unknown platform"),
                 exe ? std::format(", {}", exe->string()) : "");
    return 0;
}

/**
 * @brief Where `cx skills install` writes: `--dir`, `--global`'s `~/.claude/skills`, else the
 *        project's (workspace root's) `.claude/skills`, or the current directory's without a project.
 *
 * @param m The parsed arguments
 * @return The skills directory, or an error when the home directory isn't known
 */
Result<path> skills_dir(const Matches& m) {
    if (const auto dir = m.value("dir")) {
        return fs::absolute(*dir);
    }
    if (m.flag("global")) {
#ifdef _WIN32
        const char* home = std::getenv("USERPROFILE");
#else
        const char* home = std::getenv("HOME");
#endif
        if (home == nullptr || *home == '\0') {
            return fail("cannot find the home directory for `--global`; give the directory with `--dir`");
        }
        return path{home} / ".claude" / "skills";
    }
    return fs::current_path().transform([](const path& cwd) {
        const auto package = find_project_root(cwd);
        const auto root = package ? find_workspace_root(*package).value_or(*package) : cwd;
        return root / ".claude" / "skills";
    });
}

/** @brief `cx skills list|install`: the agent skills compiled into this cx. */
Result<int> cmd_skills(const Matches& m) {
    const auto files = skills::embedded();
    const auto known = skills::list(files);
    if (*m.subcommand() == "list") {
        if (messages::json_mode()) {
            for (const auto& skill : known) {
                auto msg = messages::message("skill");
                msg.set("name", skill.name);
                msg.set("description", skill.description);
                msg.set("files", skill.files);
                messages::emit(msg);
            }
            return 0;
        }
        for (const auto& skill : known) {
            std::println("{}", term::paint(skill.name, term::Style::Literal, term::Stream::Out));
            std::println("    {}", skill.description);
        }
        return 0;
    }
    const auto names = m.values("skill");
    return skills_dir(m).and_then([&](const path& dir) {
        return skills::install(files, dir, names).transform([&](std::size_t written) {
            const auto count = names.empty() ? known.size() : names.size();
            term::status("Installed", "{} skill{} ({} file{}) for cx {} in `{}`", count, count == 1 ? "" : "s", written,
                         written == 1 ? "" : "s", kVersion, dir.string());
            return 0;
        });
    });
}

Result<int> cmd_config(const Matches& m) {
    const auto action = *m.subcommand();
    if (action == "list") {
        return config_list();
    }
    // The parser has checked the arguments each subcommand requires.
    const auto key = m.positional(0).value_or("");
    if (action == "get") {
        return config_get(key);
    }
    if (action == "set") {
        return config_set(m, key, m.positional(1).value_or(""));
    }
    return config_unset(m, key);
}

/// The provider `cx login` and `cx logout` use: the registry's first.
credential::Provider login_provider(const std::optional<std::string>& registry) {
    return config::current().providers(registry).front();
}

credential::Request credential_request(const std::optional<std::string>& registry) {
    auto url = config::current().registry_url(registry);
    return {.registry = config::registry_name(registry), .index_url = url ? *url : std::string{}};
}

Result<int> cmd_login(const Matches& m) {
    const auto registry = m.value("registry");
    const auto name = config::registry_name(registry);
    if (term::stdin_is_terminal()) {
        std::print(stderr, "Paste the token for registry `{}` and press Enter: ", name);
        std::fflush(stderr);
    }
    std::string line;
    std::getline(std::cin, line);
    const auto token = trim(line);
    if (token.empty()) {
        return fail("no token was given on standard input; usage: `echo <TOKEN> | cx login{}`",
                    registry ? " --registry " + *registry : "");
    }
    const auto provider = login_provider(registry);
    return credential::store(provider, credential_request(registry), token).transform([&] {
        term::status("Login", "token for registry `{}` saved in {}", name, credential::location(provider));
        return 0;
    });
}

Result<int> cmd_logout(const Matches& m) {
    const auto registry = m.value("registry");
    const auto name = config::registry_name(registry);
    const auto provider = login_provider(registry);
    return credential::erase(provider, credential_request(registry)).and_then([&](bool removed) -> Result<int> {
        if (!removed) {
            return fail("no token is stored for registry `{}` in {}", name, credential::location(provider));
        }
        term::status("Logout", "removed the token for registry `{}` from {}", name, credential::location(provider));
        return 0;
    });
}

// --- registry -------------------------------------------------------------

Result<int> cmd_completions(const Matches& m);

struct Entry {
    Command spec;
    std::function<Result<int>(const Matches&)> run;
};

/** The table with each command's long description from `cli/command_docs`. */
std::vector<Entry> documented(std::vector<Entry> entries) {
    for (auto& entry : entries) {
        command_docs::attach(entry.spec);
    }
    return entries;
}

const std::vector<Entry>& commands() {
    // Arguments and options that several subcommands share.
    const Positional kFuzzName = completing({"NAME", "The fuzz target", false}, Complete::Fuzz);
    const std::string kLibFuzzerArgs = "Arguments passed to libFuzzer";
    const Option kCacheKind = choices(
        {"kind", 0, "KIND",
         "Only this kind: registry, index, git, artifacts, tools, toolchains, install, scripts, patched, conan, "
         "std-modules, runs or index-checks (repeatable)",
         true},
        {"registry", "index", "git", "artifacts", "tools", "toolchains", "install", "scripts", "patched", "conan",
         "std-modules", "runs", "index-checks"});
    const Option kDryRun{"dry-run", 0, "", "Show what would be removed, and remove nothing"};
    const Positional kOwnerPackage{"NAME", "The package", true};
    const Positional kOwner{"OWNER", "A user, or `team:<name>`", true};
    const Positional kConfigKey{"KEY", "The setting, e.g. `registries.default` or `build.jobs`", true};
    const Option kConfigProject{"project", 0, "", "Edit the project's .cx/config.toml instead of the user file"};
    static const std::vector<Entry> list = documented({
        {{"new",
          "Create a new cx package in a new directory",
          {completing({"PATH", "Directory to create", true}, Complete::Dir)},
          new_options(),
          std::nullopt},
         cmd_new},
        {{"init",
          "Create a new cx package in an existing directory",
          {completing({"PATH", "Directory (default: .)", false}, Complete::Dir)},
          init_options(),
          std::nullopt},
         cmd_init},
        {{"check",
          "Check the current package for errors without generating code or linking",
          {},
          with_common(with_features({kRelease,
                                     kProfile,
                                     kPlatform,
                                     kJobs,
                                     kLocked,
                                     kDenyWarnings,
                                     {"all-targets", 0, "", "Also check tests, examples and benches"},
                                     kUnusedDeps,
                                     kEachFeature,
                                     kFeaturePowerset,
                                     kFeatureDepth})),
          std::nullopt},
         cmd_check},
        {{"expand",
          "Print a source file after the preprocessor, with the build's flags and defines",
          {completing({"FILE", "A source file of the package or of a dependency", true}, Complete::File)},
          with_common(with_features({kRelease,
                                     kProfile,
                                     kPlatform,
                                     kJobs,
                                     kLocked,
                                     {"line-markers", 0, "", "Keep the preprocessor's `# <line> \"<file>\"` lines"}})),
          std::nullopt},
         cmd_expand},
        {{"asm",
          "Print the assembly the compiler generates for a source file, or for the functions matching FILTER",
          {completing({"FILE", "A source file of the package or of a dependency", true}, Complete::File),
           {"FILTER", "Only functions whose demangled name contains FILTER", false}},
          with_common(with_features({kRelease,
                                     kProfile,
                                     kPlatform,
                                     kJobs,
                                     kLocked,
                                     {"intel", 0, "", "Intel syntax (x86)"},
                                     {"att", 0, "", "AT&T syntax (x86)"},
                                     {"source", 0, "", "Interleave the source lines"}})),
          std::nullopt},
         cmd_asm},
        {{"debug",
          "Build, then start a binary, example or test program under a debugger",
          {},
          with_common(with_features(
              {kRelease,
               kProfile,
               kPlatform,
               kJobs,
               kLocked,
               completing({"bin", 0, "NAME", "Binary to debug (default: the one `cx run` runs; no NAME lists them)",
                           false, true},
                          Complete::Bin),
               completing({"example", 0, "NAME", "Example to debug (no NAME lists them)", false, true},
                          Complete::Example),
               completing({"test", 0, "NAME", "Test program to debug (run in its package's directory)"},
                          Complete::Test),
               completing(choices({"debugger", 0, "NAME",
                                   "`gdb`, `lldb`, `vs`, or a debugger's path (default: "
                                   "follows the compiler)"},
                                  {"gdb", "lldb", "vs"}),
                          Complete::File),
               {"gdb-port", 0, "PORT", "With a QEMU runner (`--target`): the port it waits on (default 1234)"}})),
          "Arguments passed to the program"},
         cmd_debug},
        {{"build",
          "Compile the current package and its dependencies",
          {},
          with_common(with_features(
              {kRelease,
               kProfile,
               kPlatform,
               kJobs,
               kLocked,
               kDenyWarnings,
               {"bins", 0, "", "Build the binaries (they are always built)"},
               {"tests", 0, "", "Also build the test executables"},
               {"examples", 0, "", "Also build the examples"},
               completing(
                   {"example", 0, "NAME", "Also build this example (repeatable; no NAME lists them)", true, true},
                   Complete::Example),
               {"benches", 0, "", "Also build the benchmarks"},
               {"all-targets", 0, "", "Also build tests, examples and benchmarks"},
               detailed(choices({"timings", 0, "KIND",
                                 "Write a report of where the time went to target/cx-timings/: `html` (default), "
                                 "`json` (also `timing-info` messages) or `trace` (also Clang's -ftime-trace of the "
                                 "package)",
                                 false, true},
                                {"html", "json", "trace"}),
                        "See [Build timings](../output.md#build-timings)."),
               kUnusedDeps,
               kEachFeature,
               kFeaturePowerset,
               kFeatureDepth})),
          std::nullopt},
         cmd_build},
        {{"run",
          "Build and run a binary or example of the package, or a single-file program",
          {completing(
              {"SCRIPT", "A C or C++ file with an embedded manifest to build and run instead (see --script)", false},
              Complete::File)},
          with_common(with_features(
              {kRelease,
               kProfile,
               kPlatform,
               kJobs,
               kLocked,
               kDenyWarnings,
               completing({"bin", 0, "NAME",
                           "Binary to run (default: the only one, or `default-run`; no NAME lists them)", false, true},
                          Complete::Bin),
               completing({"example", 0, "NAME", "Example to run (no NAME lists them)", false, true},
                          Complete::Example),
               {"script", 0, "", "SCRIPT is a single-file program, whatever its extension (for `#!` lines)"},
               kCoverage,
               kCoverageReport,
               kCoverageOutput,
               kCoverageDeps})),
          "Arguments passed to the program"},
         cmd_run},
        {{"test",
          "Build and run the tests in tests/",
          {{"FILTER", "Only run tests whose name contains FILTER (inside a member: its stem)", false}},
          with_common(with_features(
              {kRelease,
               kProfile,
               kPlatform,
               kJobs,
               kLocked,
               kDenyWarnings,
               detailed(
                   completing({"test", 0, "NAME", "Only run this test program (repeatable)", true}, Complete::Test),
                   "The whole name or the stem; with a test framework, all of the program's cases."),
               {"exact", 0, "", "FILTER must match the whole name (or the stem)"},
               {"no-fail-fast", 0, "", "Run every test, even after one failed"},
               detailed(
                   {"timeout", 0, "SECS", "Seconds each test program may run (default: `test.timeout`, else none)"},
                   "With a test framework, each case may run this long."),
               detailed(completing({"junit", 0, "FILE", "Also write a JUnit XML report to FILE"}, Complete::File),
                        "ctest's report."),
               {"list", 0, "", "Print the names of the tests, and run none"},
               kCoverage,
               kCoverageReport,
               kCoverageOutput,
               kCoverageDeps,
               kUnusedDeps,
               kEachFeature,
               kFeaturePowerset,
               kFeatureDepth})),
          "Arguments passed to ctest"},
         cmd_test},
        {trailing({"watch",
                   "Run a cx command (default: `check`) again whenever the package's files change",
                   {},
                   with_common({detailed({"exec", 'x', "COMMAND",
                                          "A cx command to run, such as 'cx test' (repeatable; in order)", true},
                                         "The commands stop at the first one that fails."),
                                {"no-clear", 0, "", "Don't clear the screen before each run"}}),
                   "The cx command and its arguments, e.g. `test parser` or `run -- --port 8080`"},
                  Complete::Command),
         cmd_watch},
        {{"fuzz",
          "Build the libFuzzer targets in fuzz/ (the `fuzz` profile, with Clang) and run them",
          {},
          with_common(with_features({kProfile, kJobs, kLocked})),
          std::nullopt,
          {{"list", "List the fuzz targets", {}, {}, std::nullopt},
           {"run",
            "Build a fuzz target and run it until Ctrl-C, a crash or `--time`",
            {kFuzzName},
            {{"time", 0, "SECS", "Stop after SECS seconds (default: until Ctrl-C or a crash)"},
             {"all", 0, "", "Run every fuzz target, one after the other (needs --time)"}},
            kLibFuzzerArgs},
           {"reproduce",
            "Build a fuzz target and run it once on an input, such as a crash",
            {kFuzzName, completing({"INPUT", "The input to run once", false}, Complete::File)},
            {},
            kLibFuzzerArgs},
           {"minimize", "Minimize a fuzz target's corpus in target/fuzz/corpus/", {kFuzzName}, {}, kLibFuzzerArgs}}},
         cmd_fuzz},
        {{"bench",
          "Build the benchmarks in benches/ (release profile) and run them",
          {},
          with_common(with_features(
              {kRelease,
               {"debug", 0, "", "Build with the `debug` profile instead of `release`"},
               completing({"profile", 0, "NAME", "Build with the given profile (default: `release`)"},
                          Complete::Profile),
               kPlatform,
               kJobs,
               kLocked,
               completing({"bench", 0, "NAME", "Only run this benchmark"}, Complete::Bench),
               {"save-baseline", 0, "NAME", "Store the results as the baseline NAME (in target/bench/)"},
               {"baseline", 0, "NAME", "Compare the results with the baseline NAME"},
               detailed({"threshold", 0, "PCT", "With --baseline: fail if a benchmark got more than PCT% slower"},
                        "`3%` or `3`. A change within the two runs' noise never fails.")})),
          "Arguments passed to each benchmark"},
         cmd_bench},
        {{"clean",
          "Remove the target directory",
          {},
          with_common(
              {{"release", 'r', "", "Only remove release artifacts"},
               {"debug", 0, "", "Only remove debug artifacts"},
               completing({"profile", 0, "NAME", "Only remove the artifacts of this profile"}, Complete::Profile),
               {"target", 0, "TRIPLE", "Only remove the artifacts built for this target"},
               {"gc", 0, "", "Only remove stale directories: removed profiles, targets unused for 90 days"}}),
          std::nullopt},
         cmd_clean},
        {{"cache",
          "Show or clean up cx's cache (downloads, checkouts, compiled dependencies, tools)",
          {},
          with_common({}),
          std::nullopt,
          {{"info", "Show where the cache is, and its entries, size and oldest use by kind", {}, {}, std::nullopt},
           {"gc",
            "Remove entries that weren't used for a while (never what this project's cx.lock needs)",
            {},
            {{"max-age", 0, "AGE", "Remove what wasn't used for this long, e.g. 30d (default: 90d)"},
             {"max-size", 0, "SIZE", "Then remove the least recently used until this much is left, e.g. 10GiB"},
             kCacheKind,
             kDryRun},
            std::nullopt},
           {"clean",
            "Remove every cache entry (or every one of the given kinds)",
            {},
            {kCacheKind, kDryRun},
            std::nullopt}}},
         cmd_cache},
        {{"add",
          "Add a dependency to cx.toml",
          {{"NAME[@REQ]", "Dependency name, optionally with a version requirement", true}},
          with_common({
              {"git", 0, "URL", "Git repository URL"},
              {"tag", 0, "TAG", "Git tag to use"},
              {"branch", 0, "BRANCH", "Git branch to use"},
              {"rev", 0, "REV", "Git revision (commit) to use"},
              completing({"path", 0, "PATH", "Local path to the dependency"}, Complete::Dir),
              {"system", 0, "", "Use an installed package found with CMake's find_package()"},
              {"vcpkg", 0, "", "Install the vcpkg port NAME, then find it with find_package()"},
              detailed(
                  {"conan", 0, "REFERENCE",
                   "Install with Conan (`openssl/3.3.2`; no REFERENCE: NAME at any version), then find_package() it",
                   false, true},
                  "See [Conan](../dependencies.md#conan)."),
              {"remote", 0, "REMOTE", "With --conan: the Conan remote to install from"},
              detailed({"xmake", 0, "SPEC", "Install with xrepo (`glfw 3.4`; no SPEC: NAME), linked as NAME::NAME",
                        false, true},
                       "See [xmake](../dependencies.md#xmake)."),
              detailed(
                  {"pkg-config", 0, "MODULE", "Use an installed library found with pkg-config (implies --system)"},
                  "`--version` is then the module's requirement. See [pkg-config](../dependencies.md#pkg-config)."),
              choices({"build-system", 0, "SYSTEM",
                       "How a git/path source without cx.toml builds: cmake, configure, scons"},
                      {"cmake", "configure", "scons"}),
              {"lib", 0, "NAME", "Library a configure/SCons project builds (repeatable; default: NAME)", true},
              {"registry", 0, "NAME", "Registry to use (default: $CX_REGISTRY)"},
              {"package", 0, "NAME", "find_package() name for --system or --vcpkg (default: NAME)"},
              {"version", 0, "VERSION",
               "Version requirement (registry), exact version (plain CMake git/path), or minimum (--system, "
               "--vcpkg)"},
              {"component", 0, "NAME", "find_package() component for --system or --vcpkg (repeatable)", true},
              {"target", 0, "TARGET", "CMake target to link (repeatable; default: guessed)", true},
              {"option", 0, "KEY=VALUE", "CMake option for the dependency (repeatable)", true},
              {"dev", 0, "", "Add as a dev-dependency (only used by tests)"},
              {"optional", 0, "", "Only include the dependency when a feature enables it"},
              {"features", 'F', "LIST", "Features of the dependency to enable (comma-separated, repeatable)", true},
              {"no-default-features", 0, "", "Do not enable the dependency's `default` feature"},
              detailed({"public", 0, "", "Part of the library's interface: users get its headers too"},
                       "Writes `public = true`."),
              {"build", 0, "", "Add to [build-dependencies]: a tool whose binaries `[[generate]]` runs"},
              {"platform", 0, "COND", "Only on these platforms: `cfg(...)` or a triple ([target.<COND>.dependencies])"},
              detailed(completing({"script", 0, "FILE",
                                   "Edit the manifest embedded in this single-file program instead of cx.toml"},
                                  Complete::File),
                       "See [Single-file programs](../scripts.md)."),
          }),
          std::nullopt},
         cmd_add},
        {{"remove",
          "Remove a dependency from cx.toml",
          {completing({"NAME", "Dependency name", true}, Complete::Dependency)},
          with_common(
              {{"dev", 0, "", "Remove from dev-dependencies"},
               completing({"script", 0, "FILE", "Edit the manifest embedded in this single-file program instead"},
                          Complete::File)}),
          std::nullopt},
         cmd_remove},
        {trailing_names(
             {"update",
              "Update locked dependencies to the newest versions allowed by cx.toml",
              {},
              with_common(
                  {choices({"resolution", 0, "STRATEGY", "Prefer `highest` (default) or `lowest` allowed versions"},
                           {"highest", "lowest"}),
                   detailed({"precise", 0, "VERSION",
                             "Lock the one package named to exactly VERSION, keeping everything else"},
                            "See [Updating](../lockfile.md#updating)."),
                   detailed({"exclude-newer", 0, "TIME",
                             "Leave out versions published after TIME (`2026-11-01` or RFC 3339), instead of "
                             "`resolver.exclude-newer`"},
                            "See [Resolving as of a date](../dependencies.md#resolving-as-of-a-date)."),
                   {"cooldown", 0, "DURATION",
                    "Leave out versions younger than DURATION (`7d`, `12h`; `0` for none), instead of "
                    "`resolver.cooldown`"},
                   detailed({"upgrade", 0, "", "Raise the requirements in cx.toml first, as `cx upgrade` does"},
                            "The same as [`cx upgrade`](#cx-upgrade) with the same packages; not with `--precise`, "
                            "`--resolution`, `--script`, `--exclude-newer` or `--cooldown`."),
                   {"incompatible", 0, "", "With --upgrade: also move to releases the requirement doesn't allow"},
                   {"dry-run", 0, "", "With --upgrade: show what would change, and change nothing"},
                   completing(
                       {"script", 0, "FILE", "Resolve this single-file program, and write `<FILE>.lock` next to it"},
                       Complete::File),
                   kPackage,
                   kWorkspace}),
              "Only update these packages (default: all)"},
             Complete::Locked),
         cmd_update},
        {trailing_names(
             {"upgrade",
              "Raise the version requirements in cx.toml to the newest releases, then update cx.lock",
              {},
              with_common({{"incompatible", 0, "", "Also move to releases the requirement doesn't allow (^1 -> ^2)"},
                           {"dry-run", 0, "", "Show what would change, and change nothing"},
                           {"locked", 0, "", "Refused: `cx upgrade` exists to change cx.toml and cx.lock"},
                           kPackage,
                           kWorkspace}),
              "Only upgrade these dependencies (default: all; pinned and bounded ones only when named)"},
             Complete::Dependency),
         cmd_upgrade},
        {{"lock",
          "Resolve the dependencies and write cx.lock, building nothing (also resolves merge conflicts)",
          {completing({"BASE", "With --merge: the merge base's cx.lock (git's %O)", false}, Complete::File),
           completing({"OURS", "With --merge: our cx.lock, which receives the result (git's %A)", false},
                      Complete::File),
           completing({"THEIRS", "With --merge: their cx.lock (git's %B)", false}, Complete::File)},
          with_common({{"check", 0, "", "Fail if cx.lock is out of date or conflicted, and change nothing"},
                       {"merge", 0, "", "Merge BASE, OURS and THEIRS into OURS (a git merge driver)"}}),
          std::nullopt},
         cmd_lock},
        {{"tree",
          "Display the dependency tree",
          {},
          with_common(with_features(
              {kLocked,
               {"target", 0, "TRIPLE", "Show the dependencies used for this target"},
               completing({"invert", 'i', "NAME", "Show what depends on NAME, up to the root"}, Complete::Locked),
               {"depth", 0, "N", "Show only N levels below the first line"},
               detailed(choices({"edges", 'e', "KIND", "`features`: also show which features each edge enables"},
                                {"features"}),
                        "`(enables color via pretty)` is the parent's `pretty` feature, a bare name the declaration's "
                        "`features`.")})),
          std::nullopt},
         cmd_tree},
        {{"why",
          "Show why a package (or a feature, NAME[FEATURE]) is a dependency, or which setting adds a define, flag "
          "or compiler",
          {completing({"NAME[FEATURE]", "The package, optionally with one of its features", false}, Complete::Locked)},
          with_common(with_features(
              {kLocked,
               {"target", 0, "TRIPLE", "Use the dependencies and toolchain of this target"},
               {"define", 0, "NAME", "Show which settings define NAME, for which packages"},
               {"flag", 0, "FLAG", "Show which settings add FLAG (e.g. `-fsanitize=address`, `-O2`)"},
               {"toolchain", 0, "", "Show the C and C++ compilers and which setting chose them"},
               completing({"source", 0, "FILE", "Show what compiles FILE, with which settings and command line"},
                          Complete::File),
               {"release", 'r', "", "Explain the settings of the `release` profile"},
               completing({"profile", 0, "NAME", "Explain the settings of this profile (default: `debug`)"},
                          Complete::Profile),
               {"deny-warnings", 0, "", "Explain the settings as `--deny-warnings` would build"}})),
          std::nullopt},
         cmd_why},
        {{"search",
          "Search the registry for packages by name and description",
          {{"QUERY", "Text to look for (an empty QUERY lists every package)", true}},
          with_common({{"registry", 0, "NAME", "Registry to search (default: the default registry)"},
                       {"limit", 0, "N", "Show at most N packages (default: 20)"},
                       kMessageFormat}),
          std::nullopt},
         cmd_search},
        {{"info",
          "Show a package from the registry: versions, features, dependencies",
          {{"NAME[@REQ]", "The package, and optionally a version or requirement (default: the newest)", true}},
          with_common({{"registry", 0, "NAME", "Registry to look in (default: the default registry)"},
                       {"usage", 0, "", "Print the package's usage notes for coding agents (downloads it)"},
                       kMessageFormat}),
          std::nullopt},
         cmd_info},
        {{"outdated",
          "Show dependencies with newer versions: compatible with cx.toml, or not",
          {},
          with_common({{"depth", 0, "N", "Also show dependencies of dependencies, N levels deep (default: 1)"},
                       kPackage,
                       kWorkspace,
                       kMessageFormat}),
          std::nullopt},
         cmd_outdated},
        {{"generate",
          "Write the CMake project for IDEs and print its path",
          {},
          with_common(with_features({kLocked})),
          std::nullopt},
         cmd_generate},
        {{"cmake-provider",
          "Resolve and fetch the dependencies for a CMake project, and print the provider.cmake to pass to CMake",
          {},
          with_common(with_features({kLocked})),
          std::nullopt},
         cmd_cmake_provider},
        {{"metadata",
          "Print the resolved packages, their targets and the build paths as JSON",
          {},
          with_common({kRelease, kProfile, kPlatform, kLocked, kFeatures, kNoDefaultFeatures, kAllFeatures, kPackage,
                       kWorkspace}),
          std::nullopt},
         cmd_metadata},
        {{"version",
          "Print the package's version (each member's in a workspace); `cx --version` prints cx's",
          {},
          with_common({{"short", 0, "", "Print only the version number"}, kPackage, kWorkspace}),
          std::nullopt},
         cmd_version},
        {{"index",
          "Manage a static registry index: signing keys, signatures and search.toml",
          {},
          with_common({}),
          std::nullopt,
          {{"keygen",
            "Write a new secret signing key, and print its public key",
            {},
            {completing({"out", 0, "FILE", "Where to write the secret key (never over an existing file)"},
                        Complete::File)},
            std::nullopt},
           {"sign",
            "Sign every index file in a directory, or one file",
            {completing(
                {"PATH", "The index directory (default: .), or one file such as a release's cx-release.toml", false},
                Complete::File)},
            {completing({"key", 0, "FILE", "The secret key to sign with"}, Complete::File),
             {"valid-for", 0, "TIME",
              "cx refuses the index after this long unless it is signed again (`14d`; default: as before, or never)"}},
            std::nullopt},
           {"search",
            "Write search.toml (what `cx search` reads) from the index's package files",
            {completing({"DIR", "The index directory (default: .)", false}, Complete::Dir)},
            {completing({"key", 0, "FILE", "Also sign search.toml with this secret key"}, Complete::File)},
            std::nullopt},
           {"init",
            "Start the repository of an index: config.toml, and GitHub workflows that check, update and publish it",
            {completing({"DIR", "Where to write it (default: .)", false}, Complete::Dir)},
            {},
            std::nullopt},
           trailing_names({"import",
                           "Draft entries from vcpkg ports or Conan recipes",
                           {{"KIND", "What to read: `vcpkg` or `conan`", true, {"vcpkg", "conan"}},
                            completing({"FROM", "vcpkg's `ports` or conan-center-index's `recipes` directory", true},
                                       Complete::Dir)},
                           {kIndexDir,
                            {"version", 0, "VERSION", "The recipe's version (Conan; default: the newest)"},
                            {"with-dependencies", 0, "", "Also import the dependencies that the index lacks, first"},
                            {"dry-run", 0, "", "Print the entries instead of adding them"}},
                           "The ports or recipes"},
                          Complete::None),
           trailing_names(
               {"check",
                "Build versions as a user would, with nothing from the cache",
                {},
                {kIndexDir,
                 completing({"profile", 0, "NAME", "Build this profile (repeatable; default: debug and release)", true},
                            Complete::Profile),
                 {"target", 0, "TRIPLE", "Cross-compile for this target instead of the host (repeatable)", true},
                 {"header", 0, "HEADER", "The header the test program includes (`\"\"`: none)"},
                 {"record", 0, "", "Write the results into the index's checks.toml"},
                 {"changed-since", 0, "REF", "Check what was added or changed since this branch or commit"},
                 {"dependents", 0, "", "With `--changed-since`: check what depends on the changed packages instead"},
                 {"all", 0, "", "Check the newest version of every package"},
                 {"shard", 0, "K/N", "Only check the K-th of N parts, to spread the work over machines"},
                 {"feature-sets", 0, "", "Also build with no features and with all of them"},
                 {"link-all", 0, "", "Link every object, also of packages that upstream's own CMake builds"},
                 {"jobs", 'j', "N", "Check this many packages at once (default: 1); their output goes to log files"},
                 {"resume", 0, "", "Skip what passed before, if nothing that could change the result is different"},
                 {"isolated", 0, "", "Build in a container without a network or other libraries (Linux)"},
                 {"image", 0, "NAME", "With `--isolated`: use this image instead of cx's own"},
                 {"pending", 0, "", "Check what a `cx-registry` has no result for, and send it the results"},
                 {"registry", 0, "NAME", "The registry of `--pending` (default: the default one)"},
                 {"every", 0, "TIME", "With `--pending`: look for new versions this often (`5m`), forever"}},
                "The packages, as `NAME` (its newest version) or `NAME@VERSION`"},
               Complete::None),
           {"lint",
            "Check entries without building them: fields, overlays, dependencies, and that published versions stay",
            {},
            {kIndexDir, {"changed-since", 0, "REF", "Only what was added or changed since this branch or commit"}},
            std::nullopt},
           {"revise",
            "Copy a published entry as its next revision, to repair it there",
            {{"PACKAGE", "The package, as `NAME` (its newest version) or `NAME@VERSION`", true}},
            {kIndexDir},
            std::nullopt},
           {"overlay",
            "Write the CMakeLists.txt of an entry's overlay, or bring its checksums up to date",
            {{"PACKAGE", "The package, as `NAME` (its newest version) or `NAME@VERSION`", true}},
            {kIndexDir,
             {"header-only", 0, "", "The library is headers only"},
             {"sources", 0, "GLOB", "Compile these sources of the archive, such as `src/*.c` (repeatable)", true},
             {"include", 0, "DIR", "Where the headers are (repeatable; default: `include`, else the top)", true},
             {"subdirectory", 0, "DIR", "Upstream's CMake project is in this directory"},
             {"threads", 0, "", "Link the system's thread library"},
             {"math", 0, "", "Link the system's math library (`m`)"},
             {"changed-since", 0, "REF",
              "Entries of this branch or commit are published (default: the repository's default branch)"}},
            std::nullopt},
           {"archives",
            "Download upstream's archives, and report those that changed or are gone",
            {},
            {kIndexDir, completing({"out", 0, "DIR", "Keep them as DIR/archives/<sha256>, for an `archive-mirror`"},
                                   Complete::Dir)},
            std::nullopt},
           trailing_names({"bump",
                           "Add upstream's newest releases of packages",
                           {},
                           {kIndexDir,
                            {"version", 0, "VERSION", "Upstream's version to add (default: the newest)"},
                            {"all", 0, "", "Every package with an upstream archive"},
                            {"no-check", 0, "", "Don't build the new version"},
                            {"dry-run", 0, "", "Print the new entries instead of adding them"}},
                           "The packages"},
                          Complete::None),
           {"site",
            "Write the index's website: a page per package, index.json and a feed of new versions",
            {completing({"DIR", "The index directory", true}, Complete::Dir),
             completing({"OUT", "Where to write the site", true}, Complete::Dir)},
            {{"url", 0, "URL", "The site's address, for the links in the feed"},
             {"title", 0, "TEXT", "The site's title (default: `cx packages`)"},
             {"readme", 0, "", "Download each package's newest version to show its README"},
             completing({"advisories", 0, "DIR", "Show the advisories of this directory on the packages' pages"},
                        Complete::Dir),
             {"repository", 0, "URL", "The index's repository on GitHub, to link to its entries and issues"},
             {"intro", 0, "", "Say on the start page what cx is and how to install it"},
             completing({"outside", 0, "DIR",
                         "Let the search find the packages of the `conan/`, `vcpkg/` and "
                         "`xmake/` checkouts in this directory"},
                        Complete::Dir)},
            std::nullopt},
           {"pubkey",
            "Print the public key of a secret key",
            {},
            {completing({"key", 0, "FILE", "The secret key"}, Complete::File)},
            std::nullopt}}},
         cmd_index},
        {{"fmt",
          "Format the package's sources with clang-format",
          {},
          with_common({{"check", 0, "", "Only list files that need formatting, and fail if there are any"},
                       kPackage,
                       kWorkspace}),
          std::nullopt},
         cmd_fmt},
        {{"lint",
          "Build, then run clang-tidy on the package's sources",
          {},
          with_common(with_features(
              {kRelease, kProfile, kPlatform, kJobs, kLocked, {"fix", 0, "", "Apply clang-tidy's fixes"}})),
          std::nullopt},
         cmd_lint},
        {{"doc",
          "Generate the API reference of the package and its dependencies with Doxygen into target/doc",
          {},
          with_common(with_features({{"open", 0, "", "Open it in the browser"},
                                     {"no-deps", 0, "", "Don't document the dependencies"},
                                     {"document-private-items", 0, "", "Also document src/ and private members"},
                                     kLocked})),
          std::nullopt},
         cmd_doc},
        {{"audit",
          "Check cx.lock against an advisory database, and the dependencies against cx.toml's [policy]",
          {},
          with_common(
              {{"db", 0, "URL", "Advisory database: a git URL or directory (default: `audit.database`)"},
               choices({"deny", 0, "KIND", "Also fail on `warnings` (unmaintained packages and the like)", true},
                       {"warnings"}),
               {"policy-only", 0, "", "Only check [policy] (licenses, sources, denied packages)"}}),
          std::nullopt},
         cmd_audit},
        {{"sbom",
          "Write a software bill of materials (CycloneDX or SPDX JSON) for the package",
          {},
          with_common(with_features(
              {kLocked,
               choices({"format", 0, "FORMAT", "`cyclonedx` (CycloneDX 1.6, default) or `spdx` (SPDX 2.3)"},
                       {"cyclonedx", "spdx"}),
               completing({"output", 'o', "FILE", "Write the document to FILE instead of stdout"}, Complete::File),
               {"target", 0, "TRIPLE", "List the dependencies used for this target"},
               {"include-dev", 0, "", "Also list dev- and build-dependencies (marked as such)"},
               {"with-vulnerabilities", 0, "", "Add `cx audit`'s vulnerabilities (CycloneDX only)"},
               {"db", 0, "URL", "Advisory database for --with-vulnerabilities (default: `audit.database`)"}})),
          std::nullopt},
         cmd_sbom},
        {{"verify",
          "Download every locked package again and check it against cx.lock; or build twice and compare (--rebuild)",
          {},
          with_common(
              {{"rebuild", 0, "",
                "Build the package, then a copy at another path, and compare the outputs (reproducible builds)"},
               kRelease,
               kProfile,
               kPlatform,
               kJobs,
               kPackage,
               kWorkspace}),
          std::nullopt},
         cmd_verify},
        {{"install",
          "Build a package in release mode and install its binaries (and with --lib, its library)",
          {{"NAME[@REQ]", "Install this package from the registry (default: the current package)", false}},
          with_common({completing({"root", 0, "DIR", "Where to install (default: $CX_INSTALL_ROOT, else ~/.local)"},
                                  Complete::Dir),
                       {"lib", 0, "", "Also install the library, its headers and a CMake package config"},
                       {"git", 0, "URL", "Install from a git repository"},
                       {"tag", 0, "TAG", "Git tag"},
                       {"branch", 0, "BRANCH", "Git branch"},
                       {"rev", 0, "REV", "Git revision"},
                       completing({"path", 0, "DIR", "Install the package in this directory"}, Complete::Dir),
                       {"registry", 0, "NAME", "Registry for NAME[@REQ] (default: the default registry)"},
                       {"debug", 0, "", "Install a debug build"},
                       {"build", 0, "", "Build NAME from source even when the registry offers a prebuilt binary"},
                       completing({"profile", 0, "NAME", "Install this profile's build (default: `release`)"},
                                  Complete::Profile),
                       kJobs,
                       kLocked,
                       kFeatures,
                       kNoDefaultFeatures,
                       kAllFeatures,
                       kPackage}),
          std::nullopt},
         cmd_install},
        {{"x",
          "Run a registry package's program without installing it: build it once (or use a prebuilt binary) and run",
          {{"NAME[@REQ]", "The package and its program (with --from: the program)", true}},
          with_common({{"from", 0, "PACKAGE[@REQ]", "The package that has the program, when its name differs"},
                       {"registry", 0, "NAME", "The registry (default: the default registry)"},
                       {"build", 0, "", "Build from source even when the registry offers a prebuilt binary"},
                       {"refresh", 0, "", "Read the registry's index again instead of its cached copy"},
                       {"profile", 0, "NAME", "Build with this profile (default: `release`)"},
                       kJobs,
                       kLocked,
                       kFeatures,
                       kNoDefaultFeatures,
                       kAllFeatures}),
          "Arguments passed to the program"},
         cmd_x},
        {{"dist",
          "Build release archives of the package's programs, with checksums and install scripts, into target/dist/",
          {},
          with_common(
              {kPlatform,
               {"all-targets", 0, "", "Build every `[dist] targets` entry that cx finds a toolchain for"},
               completing({"sign", 0, "KEY", "Sign the manifest with this secret key (`cx index keygen`)"},
                          Complete::File),
               {"manifest-only", 0, "",
                "Build nothing: write the manifest, checksums and install scripts for the archives already in "
                "target/dist/"},
               completing({"profile", 0, "NAME", "Build this profile (default: `[dist] profile`, else `release`)"},
                          Complete::Profile),
               kJobs,
               kLocked,
               kFeatures,
               kNoDefaultFeatures,
               kAllFeatures,
               kPackage}),
          std::nullopt},
         cmd_dist},
        {{"uninstall",
          "Remove a package that `cx install` installed",
          {{"NAME", "The package", true}},
          with_common({completing(
              {"root", 0, "DIR", "Where it was installed (default: $CX_INSTALL_ROOT, else ~/.local)"}, Complete::Dir)}),
          std::nullopt},
         cmd_uninstall},
        {{"vendor",
          "Copy the sources of every locked dependency into a directory, for offline builds",
          {},
          with_common(
              {completing({"dir", 0, "DIR", "Where to put them (default: `vendor`, next to cx.lock)"}, Complete::Dir),
               kLocked}),
          std::nullopt},
         cmd_vendor},
        {{"fetch",
          "Download the sources of every locked dependency into the cache, without building",
          {},
          with_common({{"target", 0, "TRIPLE", "Only what this target uses (default: every platform)"},
                       {"tools", 0, "", "Also download the compiler and build tools cx manages for this project"},
                       kLocked}),
          std::nullopt},
         cmd_fetch},
        {{"package",
          "Build a package archive in target/package and check that it builds",
          {},
          with_common({{"no-verify", 0, "", "Don't build the unpacked archive"},
                       {"no-semver-check", 0, "", "Don't compare the API with the last published version"},
                       {"list", 0, "", "Print the files that would be packaged, and stop"},
                       kPackages,
                       kPublishWorkspace}),
          std::nullopt},
         cmd_package},
        {{"semver-check",
          "Compare the public API with the last published version, and check the version bump",
          {},
          with_common(
              {{"baseline", 0, "VERSION", "Compare with this published version (default: the newest older one)"},
               {"registry", 0, "NAME", "Registry to compare with (default: the default registry)"},
               completing({"index", 0, "DIR", "Compare with the versions in this local index directory"},
                          Complete::Dir)}),
          std::nullopt},
         cmd_semver_check},
        {{"publish",
          "Package the current package and upload it to a registry",
          {},
          with_common(
              {{"registry", 0, "NAME", "Registry to publish to (default: the default registry)"},
               completing({"index", 0, "DIR", "Publish into this local index directory (a static registry)"},
                          Complete::Dir),
               kPackages,
               kPublishWorkspace,
               {"dry-run", 0, "", "Do everything except uploading"},
               {"no-verify", 0, "", "Don't build the unpacked archive"},
               {"no-semver-check", 0, "", "Don't compare the API with the last published version"},
               detailed(completing({"binaries", 0, "DIR",
                                    "Also publish the prebuilt binaries `cx dist` wrote into DIR (e.g. target/dist)"},
                                   Complete::Dir),
                        "See [Prebuilt binaries](../publishing.md#prebuilt-binaries)."),
               completing({"sign-key", 0, "FILE", "Sign the changed index file with this key (static registries)"},
                          Complete::File)}),
          std::nullopt},
         cmd_publish},
        {{"yank",
          "Mark a published version as yanked (or not, with --undo)",
          {{"NAME@VERSION", "The version to yank", true}},
          with_common(
              {{"undo", 0, "", "Undo a yank"},
               {"registry", 0, "NAME", "Registry (default: the default registry)"},
               completing({"index", 0, "DIR", "Yank in this local index directory (a static registry)"}, Complete::Dir),
               completing({"sign-key", 0, "FILE", "Sign the changed index file with this key (static registries)"},
                          Complete::File)}),
          std::nullopt},
         cmd_yank},
        {{"owner",
          "List, add or remove the owners of a package on a `cx-registry` server",
          {},
          with_common({{"registry", 0, "NAME", "Registry (default: the default registry)"}}),
          std::nullopt,
          {{"list", "List the owners of a package", {kOwnerPackage}, {}, std::nullopt},
           {"add",
            "Add an owner (needs the token of a user who owns the package)",
            {kOwnerPackage, kOwner},
            {},
            std::nullopt},
           {"remove", "Remove an owner (never the last one)", {kOwnerPackage, kOwner}, {}, std::nullopt}}},
         cmd_owner},
        {{"config",
          "Show or change settings in the configuration files",
          {},
          with_common({}),
          std::nullopt,
          {{"list", "Show every setting and the file (or variable) it comes from", {}, {}, std::nullopt},
           {"get", "Print a setting's value", {kConfigKey}, {}, std::nullopt},
           {"set",
            "Change a setting in the user's config.toml (or the project's)",
            {kConfigKey, {"VALUE", "The new value (a list: comma-separated or as TOML)", true}},
            {kConfigProject},
            std::nullopt},
           {"unset",
            "Remove a setting from the user's config.toml (or the project's)",
            {kConfigKey},
            {kConfigProject},
            std::nullopt}}},
         cmd_config},
        {{"tools",
          "Show or download the external tools cx runs (CMake, Ninja, LLVM tools, Doxygen, Python, SCons, Conan, "
          "xmake, vcpkg, make, pkg-config, debuggers)",
          {},
          with_common({}),
          std::nullopt,
          {{"list", "Show each tool's version, the program cx runs and why (never downloads)", {}, {}, std::nullopt},
           {"install",
            "Download and unpack a tool's pinned release, unless it's cached",
            {choices({"TOOL",
                      "`cmake`, `ninja`, `clang-format`, `clang-tidy`, `doxygen`, `python`, `scons`, `conan` or "
                      "`xmake` (default: the first five)",
                      false},
                     {"cmake", "ninja", "clang-format", "clang-tidy", "doxygen", "python", "scons", "conan", "xmake"})},
            {},
            std::nullopt}}},
         cmd_tools},
        {{"toolchain",
          "List, download or remove the compilers cx manages (`toolchain.compiler`, e.g. \"clang@22\")",
          {},
          with_common({}),
          std::nullopt,
          {{"list",
            "Show the installed compilers and the ones cx can download for this platform",
            {},
            {},
            std::nullopt},
           {"install",
            "Download the newest pinned release matching COMPILER, unless it's installed",
            {{"COMPILER", "e.g. `clang@22` or `clang@22.1.8` (default: the project's `toolchain.compiler`)", false}},
            {{"target", 0, "TRIPLE", "A cross compiler for this target, e.g. `aarch64-linux-gnu` (GCC)"},
             {"sysroot", 0, "TRIPLE", "The sysroot of a target instead, e.g. `x86_64-linux-musl` (for Clang)"}},
            std::nullopt},
           {"remove",
            "Remove every installed release matching COMPILER",
            {{"COMPILER", "e.g. `clang@22` or `clang@22.1.8` (default: the project's `toolchain.compiler`)", false}},
            {},
            std::nullopt}}},
         cmd_toolchain},
        {{"target",
          "List the WebAssembly, Android, iOS and bare-metal target presets, or add one to .cx/config.toml",
          {},
          with_common({}),
          std::nullopt,
          {{"list",
            "Show each preset, and whether its SDK and runner were found (never downloads)",
            {},
            {},
            std::nullopt},
           {"add",
            "Write a preset's `[target.<TRIPLE>]` (toolchain file or compilers, runner, CMake values) to "
            ".cx/config.toml",
            {choices({"TRIPLE", "The preset, e.g. `wasm32-unknown-emscripten` or `aarch64-linux-android`", true},
                     {"wasm32-unknown-emscripten", "wasm32-wasip1", "aarch64-linux-android", "x86_64-linux-android",
                      "aarch64-apple-ios", "aarch64-apple-ios-sim", "thumbv6m-none-eabi", "thumbv7m-none-eabi",
                      "thumbv7em-none-eabi", "thumbv7em-none-eabihf", "thumbv8m.main-none-eabi",
                      "thumbv8m.main-none-eabihf", "riscv32imac-unknown-none-elf", "riscv64gc-unknown-none-elf",
                      "xtensa-esp32-none-elf"})},
            {{"api", 0, "LEVEL", "Android: the API level (default: 24); iOS: the deployment target (default: 15.0)"}},
            std::nullopt}}},
         cmd_target},
        {{"self",
          "Update cx itself to the latest release (or another version), or show which cx this is",
          {},
          with_common({}),
          std::nullopt,
          {{"update",
            "Replace this cx with the latest release (or VERSION), after checking it",
            {{"VERSION", "The version to install, e.g. `0.0.5` (default: the latest)", false}},
            {{"dry-run", 0, "", "Show what would be installed, and change nothing"}},
            std::nullopt},
           {"version", "Print this cx's version, platform and path", {}, {}, std::nullopt}}},
         cmd_self},
        {{"mcp",
          "Serve cx's commands as tools to coding agents (Model Context Protocol on stdin and stdout)",
          {},
          {},
          std::nullopt},
         [](const Matches&) { return mcp::serve(); }},
        {{"skills",
          "List or install the agent skills (Claude Code) that describe this cx",
          {},
          with_common({}),
          std::nullopt,
          {{"list", "List the skills compiled into this cx", {}, {kMessageFormat}, std::nullopt},
           {"install",
            "Write the skills into the project's `.claude/skills/` (replacing older copies of cx's skills)",
            {},
            {{"skill", 0, "NAME", "Only this skill (repeatable)", true},
             {"global", 0, "", "Install into `~/.claude/skills/`, for every project"},
             completing({"dir", 0, "DIR", "Install into this skills directory"}, Complete::Dir)},
            std::nullopt}}},
         cmd_skills},
        {{"completions",
          "Print the completion script for a shell (bash, zsh, fish or powershell), or write man pages",
          {choices({"SHELL", "`bash`, `zsh`, `fish` or `powershell`; or `man`, for man pages", true},
                   [] {
                       auto names = completions::shell_names();
                       names.emplace_back("man");
                       return names;
                   }()),
           completing({"DIR", "With `man`: the directory to write `cx.1`, `cx-build.1`, ... into"}, Complete::Dir)},
          with_common({}),
          std::nullopt},
         cmd_completions},
        {{"login",
          "Store a registry token (read from standard input) with the registry's credential provider",
          {},
          with_common({{"registry", 0, "NAME", "Registry the token is for (default: the default registry)"}}),
          std::nullopt},
         cmd_login},
        {{"logout",
          "Remove a registry token from the registry's credential provider",
          {},
          with_common({{"registry", 0, "NAME", "Registry the token is for (default: the default registry)"}}),
          std::nullopt},
         cmd_logout},
    });
    return list;
}

void print_main_help() {
    using term::Style;
    constexpr auto kOut = term::Stream::Out;
    const auto header = [](std::string_view text) { return term::paint(text, Style::Header, kOut); };
    const auto literal = [](std::string_view text, std::size_t width) {
        return term::paint_padded(text, width, Style::Literal, kOut);
    };
    std::println("cx {} - a package manager and build tool for C and C++\n", kVersion);
    std::println("{} {} {}\n", header("Usage:"), term::paint("cx", Style::Literal, kOut),
                 term::paint("[OPTIONS] <COMMAND> [ARGS]...", Style::Placeholder, kOut));
    std::println("{}", header("Commands:"));
    // Wide enough for the longest name (`semver-check`), plus a gap.
    std::size_t width = 10;
    for (const auto& entry : commands()) {
        width = std::max(width, entry.spec.name.size() + 2);
    }
    for (const auto& entry : commands()) {
        std::println("  {}{}", literal(entry.spec.name, width), entry.spec.summary);
    }
    std::println("  {}{}", literal("help", width), "Print help for a command");
    std::println("\n{}", header("Options:"));
    std::println("  {}{}", literal("-q, --quiet", 22), "Do not print cx status messages");
    std::println("  {}{}", literal("-v, --verbose", 22), "Print the commands cx runs");
    std::println("      {} {}{}", term::paint("--color", Style::Literal, kOut),
                 term::paint_padded("<WHEN>", 10, Style::Placeholder, kOut), "Use colors: auto (default), always or never");
    std::println("      {}{}", term::paint_padded("--offline", 18, Style::Literal, kOut),
                 "Never use the network; use cached registry data and git clones");
    std::println("      {}{}", term::paint_padded("--list", 18, Style::Literal, kOut),
                 "List commands, aliases and external `cx-*` commands");
    std::println("  {}{}", literal("-V, --version", 22), "Print cx's version");
    std::println("  {}{}", literal("-h, --help", 22), "Print help");
    std::println("\nSee `{}` for more information on a command.",
                 term::paint("cx help <command>", Style::Literal, kOut));
}

const Entry* find_builtin(std::string_view name) {
    auto it = std::ranges::find(commands(), name, [](const Entry& e) { return std::string_view{e.spec.name}; });
    return it == commands().end() ? nullptr : &*it;
}

/// The names `cx <name>` runs without looking further: the command table and `help`.
std::vector<std::string> builtin_names() {
    std::vector<std::string> out{"help"};
    for (const auto& entry : commands()) {
        out.push_back(entry.spec.name);
    }
    return out;
}

/// The command table without the functions, as the completion scripts read it.
std::vector<Command> command_specs() {
    std::vector<Command> out;
    for (const auto& entry : commands()) {
        out.push_back(entry.spec);
    }
    return out;
}

/**
 * @brief `cx completions man <DIR>`: writes a man page for cx and for every command and subcommand.
 *
 * @param dir The directory, created when missing
 * @return 0, or an error from writing a page
 */
Result<int> write_man_pages(const path& dir) {
    const auto pages = manpages::pages(command_specs(), completions::global_options(), kVersion);
    Result<void> written = fs::create_directories(dir);
    for (const auto& page : pages) {
        written = std::move(written).and_then(
            [&] { return fs::write_if_changed(dir / page.file, page.text).transform([](bool) {}); });
    }
    return std::move(written).transform([&] {
        term::status("Generated", "{} man pages in `{}`", pages.size(), dir.string());
        return 0;
    });
}

/// `cx completions <shell>`: the script on stdout; `cx completions man <DIR>`: the man pages.
Result<int> cmd_completions(const Matches& m) {
    if (m.positional(0) == "man") {
        const auto dir = m.positional(1);
        if (!dir) {
            return fail_kind(ErrorKind::Usage, "`cx completions man` needs a directory to write the pages into: "
                                               "`cx completions man <DIR>`, e.g. `cx completions man "
                                               "~/.local/share/man/man1`");
        }
        return write_man_pages(path{*dir});
    }
    if (m.positional(1)) {
        return fail_kind(ErrorKind::Usage, "only `cx completions man` takes a directory; a completion script is "
                                           "written to standard output");
    }
    return completions::parse_shell(m.positional(0).value_or("")).transform([](completions::Shell shell) {
        std::print("{}", completions::script(shell, command_specs()));
        return 0;
    });
}

/// Loads the configuration files once per run, before the first thing that needs them.
Result<void> ensure_config() {
    static bool loaded = false;
    if (loaded) {
        return {};
    }
    return fs::current_path().and_then(config::load).transform([](config::Config config) {
        config::set_current(std::move(config));
        loaded = true;
    });
}

/// The error for a name that is no command, with the closest one as a suggestion.
Error unknown_command(std::string_view name) {
    auto candidates = builtin_names();
    const auto& aliases = config::current().alias_names();
    candidates.insert(candidates.end(), aliases.begin(), aliases.end());
    for (const auto& [plugin, _] : external::list(external::search_dirs())) {
        candidates.push_back(plugin);
    }
    if (const auto suggestion = suggest(name, candidates)) {
        return Error{std::format("no such command `{}`; did you mean `{}`? (see `cx --list`)", name, *suggestion),
                     ErrorKind::Usage};
    }
    return Error{std::format("no such command `{}`; see `cx --list`", name), ErrorKind::Usage};
}

/// Whether `--color` was given; it wins over `term.color` in the configuration.
bool g_color_flag = false;

/// `term.color` from the configuration files, unless `--color` was given. An
/// environment variable that decides colors (NO_COLOR) wins over `always`.
void apply_config_color() {
    const auto color = config::current().color();
    if (g_color_flag || !color) {
        return;
    }
    if (*color == "never") {
        term::set_color_mode(term::ColorMode::Never);
    } else if (*color == "always" && std::getenv("NO_COLOR") == nullptr) {
        term::set_color_mode(term::ColorMode::Always);
    }
}

Result<int> run_command(const Entry& entry, const std::vector<std::string>& rest) {
    for (const auto& a : rest) {
        if (a == "--") {
            break;
        }
        if (a == "-h" || a == "--help") {
            // `-h` is the summary, `--help` adds the descriptions and details.
            std::print("{}", args::help(entry.spec, rest, a == "--help"));
            return 0;
        }
    }
    auto parsed = args::parse(entry.spec, rest).transform_error(with_kind(ErrorKind::Usage));
    return std::move(parsed).and_then([&](const Matches& matches) -> Result<int> {
        if (auto loaded = ensure_config(); !loaded) {
            return forward_error(loaded);
        }
        apply_config_color();
        // Built-in commands win over aliases; say so rather than ignore it silently.
        if (const auto alias = config::current().alias(entry.spec.name)) {
            term::warn(std::format("the alias `{}` in {} is ignored, because `{}` is a built-in command",
                                   entry.spec.name, alias->second, entry.spec.name));
        }
        if (matches.flag("quiet")) {
            term::set_quiet(true);
        }
        if (matches.flag("offline")) {
            http::set_offline(true);
        }
        if (matches.flag("verbose")) {
            term::set_verbose(true);
        }
        if (const auto format = matches.value("message-format")) {
            auto chosen = messages::parse_format(*format);
            if (!chosen) {
                return std::unexpected(std::move(chosen).error().with_kind(ErrorKind::Usage));
            }
            messages::set_format(*chosen);
        }
        return entry.run(matches);
    });
}

/// The `--color` choice in effect, for external subcommands.
std::string_view color_choice() {
    switch (term::color_mode()) {
    case term::ColorMode::Always: return "always";
    case term::ColorMode::Never: return "never";
    case term::ColorMode::Auto: break;
    }
    return "auto";
}

/**
 * @brief Runs an external subcommand with cx's global options in its environment.
 *
 * Its exit code is cx's: a plugin's failure is the plugin's to report.
 *
 * @param program The `cx-<name>` program
 * @param args The arguments after the subcommand's name, unchanged
 * @return Its exit code, or an error if it could not be started
 */
Result<int> run_external(const std::filesystem::path& program, const std::vector<std::string>& args) {
    std::vector<std::string> argv{program.string()};
    argv.insert(argv.end(), args.begin(), args.end());
    process::Options options{.forward_interrupt = true};
    if (auto self = process::current_executable()) {
        options.env.emplace_back("CX", self->string());
    }
    if (auto home = fs::cache_dir()) {
        options.env.emplace_back("CX_HOME", home->string());
    }
    options.env.emplace_back("CX_TERM_COLOR", std::string{color_choice()});
    if (http::offline()) {
        options.env.emplace_back("CX_OFFLINE", "1");
    }
    if (term::verbose()) {
        options.env.emplace_back("CX_VERBOSE", "1");
    }
    if (term::quiet()) {
        options.env.emplace_back("CX_QUIET", "1");
    }
    return process::run(argv, options).transform([](const process::Output& out) { return out.exit_code; });
}

/// `cx --list`: built-in commands, aliases and external subcommands.
void print_command_list() {
    using term::Style;
    constexpr auto kOut = term::Stream::Out;
    const auto header = [](std::string_view text) { return term::paint(text, Style::Header, kOut); };
    const auto& aliases = config::current().alias_names();
    const auto plugins = external::list(external::search_dirs());
    std::size_t width = 10;
    for (const auto& entry : commands()) {
        width = std::max(width, entry.spec.name.size() + 2);
    }
    for (const auto& name : aliases) {
        width = std::max(width, name.size() + 2);
    }
    for (const auto& [name, _] : plugins) {
        width = std::max(width, name.size() + 2);
    }
    const auto literal = [&](std::string_view text) { return term::paint_padded(text, width, Style::Literal, kOut); };
    std::println("{}", header("Commands:"));
    for (const auto& entry : commands()) {
        std::println("  {}{}", literal(entry.spec.name), entry.spec.summary);
    }
    std::println("  {}{}", literal("help"), "Print help for a command");
    if (!aliases.empty()) {
        std::println("\n{}", header("Aliases:"));
        for (const auto& name : aliases) {
            std::string words;
            if (const auto alias = config::current().alias(name)) {
                for (const auto& word : alias->first) {
                    words += (words.empty() ? "" : " ") + word;
                }
            }
            const bool shadowed = find_builtin(name) != nullptr;
            std::println("  {}{}{}", literal(name), term::paint(std::format("cx {}", words), Style::Dim, kOut),
                         shadowed ? term::paint(" (ignored: a built-in command)", Style::Warning, kOut) : "");
        }
    }
    if (!plugins.empty()) {
        std::println("\n{}", header("External commands:"));
        for (const auto& [name, program] : plugins) {
            std::println("  {}{}", literal(name), term::paint(program.string(), Style::Dim, kOut));
        }
    }
}

/// Applies `--color` from anywhere on the command line (before `--`), so that even
/// help output and argument errors respect it.
Result<void> apply_color_option(const std::vector<std::string>& argv) {
    for (std::size_t i = 0; i < argv.size() && argv[i] != "--"; ++i) {
        std::optional<std::string> value;
        if (argv[i] == "--color") {
            if (i + 1 >= argv.size()) {
                return fail_kind(ErrorKind::Usage, "`--color` requires a value <WHEN>");
            }
            value = argv[i + 1];
        } else if (argv[i].starts_with("--color=")) {
            value = argv[i].substr(8);
        }
        if (value) {
            auto mode = term::parse_color_mode(*value);
            if (!mode) {
                return std::unexpected(std::move(mode).error().with_kind(ErrorKind::Usage));
            }
            term::set_color_mode(*mode);
            g_color_flag = true;
        }
    }
    return {};
}

/**
 * @brief `cx __complete <kind> [<word>...]`: prints the values a completion script asked for.
 *
 * @param rest The kind (see completions::kind_name()), then the command line after `cx`
 * @return 0, also when there is nothing to print
 */
Result<int> complete_values(const std::vector<std::string>& rest) {
    const auto kind = rest.empty() ? std::nullopt : completions::parse_kind(rest[0]);
    if (!kind) {
        return 0;
    }
    term::set_quiet(true);
    std::vector<std::string> values;
    if (*kind == Complete::Command) {
        // The scripts already know the built-in commands; these are the user's own.
        if (ensure_config()) {
            for (const auto& name : config::current().alias_names()) {
                if (find_builtin(name) == nullptr) {
                    values.push_back(name);
                }
            }
        }
        for (const auto& [name, _] : external::list(external::search_dirs())) {
            if (find_builtin(name) == nullptr) {
                values.push_back(name);
            }
        }
        std::ranges::sort(values);
        values.erase(std::ranges::unique(values).begin(), values.end());
    } else if (auto cwd = fs::current_path()) {
        const std::span<const std::string> words{rest.begin() + 1, rest.end()};
        values = completions::candidates(*kind, words, *cwd);
    }
    for (const auto& value : values) {
        std::println("{}", value);
    }
    return 0;
}

/** @brief `cx help`'s own arguments: the command words, and `--format`. */
struct HelpRequest {
    std::vector<std::string> words;
    /** "json" or "markdown"; nullopt for the text `--help` prints. */
    std::optional<std::string> format;
};

/**
 * @brief Parses `cx help [COMMAND...] [--format FMT]`.
 *
 * @param rest The arguments after `help`
 * @return The request, or a usage error for an unknown option or format
 */
Result<HelpRequest> parse_help_request(const std::vector<std::string>& rest) {
    HelpRequest out;
    for (std::size_t i = 0; i < rest.size(); ++i) {
        const auto& word = rest[i];
        std::optional<std::string> value;
        if (word == "--format") {
            if (i + 1 >= rest.size()) {
                return fail_kind(ErrorKind::Usage, "`--format` requires a value <FMT>: `text`, `json` or `markdown`");
            }
            value = rest[++i];
        } else if (word.starts_with("--format=")) {
            value = word.substr(9);
        } else if (word.starts_with('-')) {
            return fail_kind(ErrorKind::Usage, "unexpected argument `{}` for `cx help`; see `cx help help`", word);
        } else {
            out.words.push_back(word);
            continue;
        }
        if (*value != "text" && *value != "json" && *value != "markdown") {
            return fail_kind(ErrorKind::Usage,
                             "invalid value `{}` for `--format` (expected `text`, `json` or "
                             "`markdown`)",
                             *value);
        }
        out.format = *value == "text" ? std::nullopt : value;
    }
    return out;
}

/** @brief `cx help` itself, as the reference lists it. */
const Command& help_spec() {
    static const Command spec = [] {
        Command command{
            "help",
            "Print help for a command",
            {{"COMMAND", "The command, and its subcommands (`cx help cache gc`)"}},
            {choices({"format", 0, "FMT", "`text` (default), `json` or `markdown`: the reference of cx or a command"},
                     {"text", "json", "markdown"})},
            std::nullopt,
            {},
            Complete::Command};
        command_docs::attach(command);
        return command;
    }();
    return spec;
}

/** What each exit code means, for the reference and `cx help --format json`. */
std::string_view exit_code_meaning(ErrorKind kind) {
    switch (kind) {
    case ErrorKind::Other: return "any other error";
    case ErrorKind::Usage: return "usage error: an unknown command or option, a bad argument";
    case ErrorKind::Manifest: return "an invalid `cx.toml` or configuration file, or no `cx.toml` at all";
    case ErrorKind::Resolution: return "the dependencies could not be resolved";
    case ErrorKind::Network: return "a network or registry error, including what `--offline` can't find in the cache";
    case ErrorKind::Build: return "the build failed (configuring, compiling or linking; `cx check`'s errors too)";
    case ErrorKind::Test: return "tests failed";
    case ErrorKind::Locked: return "`--locked` would change `cx.lock` (or `cx-conan.lock`, `cx-xmake.lock`)";
    case ErrorKind::Audit: return "`cx audit` found advisories or policy violations";
    }
    return "";
}

constexpr std::array kExitKinds{ErrorKind::Other,      ErrorKind::Usage,   ErrorKind::Manifest,
                                ErrorKind::Resolution, ErrorKind::Network, ErrorKind::Build,
                                ErrorKind::Test,       ErrorKind::Locked,  ErrorKind::Audit};

/**
 * @brief The reference of every command in Markdown: `cx help --format markdown`, and below its title
 *        line, the book's `docs/src/reference/commands.md`.
 *
 * @param title The text of the page's `#` heading
 * @return The page
 */
std::string reference_markdown(std::string_view title) {
    // A table cell's text: `|` would end the cell.
    const auto cell = [](std::string_view text) {
        std::string out;
        for (const char c : markup::escape_html(text)) {
            out += c == '|' ? std::string{"\\|"} : std::string{c == '\n' ? ' ' : c};
        }
        return out;
    };
    std::string text =
        std::format("# {}\n\n{}\n\n## Options for every command\n\n", title, command_docs::reference_intro());
    text += "These come before the command (`cx -v build`). The first four also work after it, and `-h`/`--help` "
            "with every command, so the commands' tables below leave them out.\n\n";
    text += "| Option | Meaning |\n| --- | --- |\n";
    for (const auto& o : completions::global_options().options) {
        text += std::format("| `{}--{}{}` | {} |\n", o.short_name != 0 ? std::format("-{}, ", o.short_name) : "",
                            o.long_name, o.value_name.empty() ? "" : " <" + o.value_name + ">",
                            cell(markup::joined(o.help, o.details)));
    }
    text += std::format("\n{}\n\n## Exit codes\n\n| Code | Name | Meaning |\n| --- | --- | --- |\n",
                        command_docs::global_options_note());
    text += "| `0` | | success |\n";
    for (const auto kind : kExitKinds) {
        text += std::format("| `{}` | `{}` | {} |\n", exit_code(kind), kind_name(kind), cell(exit_code_meaning(kind)));
    }
    text += std::format("\n{}\n", command_docs::exit_codes_note());
    // Listed once above, not in every command's table.
    constexpr std::array<std::string_view, 5> kShared{"quiet", "verbose", "color", "offline", "help"};
    for (const auto& command : command_specs()) {
        text += "\n" + args::help_markdown(command, 2, kShared);
    }
    text += "\n" + args::help_markdown(help_spec(), 2, kShared);
    text += std::format("\n## cx-registry\n\n{}\n", command_docs::registry_intro());
    for (const auto& command : registry::server::command_table()) {
        text += "\n" + args::help_markdown(command, 3, kShared);
    }
    return text;
}

/**
 * @brief `cx help --format json|markdown`: the reference of every command, or of one.
 *
 * The same command table drives `--help`, the man pages and the completion scripts, so it can't
 * drift from what this cx accepts.
 *
 * @param words The command and subcommand names; empty for every command
 * @param format "json" or "markdown"
 * @return 0, or a usage error for an unknown command
 */
Result<int> print_reference(const std::vector<std::string>& words, std::string_view format) {
    const bool json = format == "json";
    if (!words.empty()) {
        const auto* entry = words[0] == "help" ? nullptr : find_builtin(words[0]);
        const auto& spec = entry != nullptr ? entry->spec : help_spec();
        if (entry == nullptr && words[0] != "help") {
            return std::unexpected(unknown_command(words[0]));
        }
        return args::subcommand_named(spec, std::span{words}.subspan(1)).transform([&](const Command& command) {
            std::print("{}", json ? args::help_json(command).pretty() + "\n" : args::help_markdown(command, 1));
            return 0;
        });
    }
    if (!json) {
        std::print("{}", reference_markdown(std::format("cx {} commands", kVersion)));
        return 0;
    }
    json::Array list;
    for (const auto& command : command_specs()) {
        list.push_back(args::help_json(command));
    }
    list.push_back(args::help_json(help_spec()));
    json::Array codes;
    for (const auto kind : kExitKinds) {
        json::Value code = json::Object{};
        code.set("code", exit_code(kind));
        code.set("kind", kind_name(kind));
        code.set("meaning", exit_code_meaning(kind));
        codes.push_back(std::move(code));
    }
    json::Value out = json::Object{};
    out.set("format_version", messages::kFormatVersion);
    out.set("program", "cx");
    out.set("version", kVersion);
    json::Array globals;
    for (const auto& o : completions::global_options().options) {
        globals.push_back(args::option_json(o));
    }
    out.set("global_options", std::move(globals));
    out.set("commands", std::move(list));
    out.set("exit_codes", std::move(codes));
    std::println("{}", out.pretty());
    return 0;
}

/**
 * @brief Runs `cx <name> <rest>`: a built-in command, an alias or an external subcommand.
 *
 * @param name The command name
 * @param rest The arguments after it
 * @param allow_alias Whether `name` may be an alias (not for the command an alias runs)
 * @return The exit code, or an error
 */
Result<int> run_named(const std::string& name, const std::vector<std::string>& rest, bool allow_alias) {
    // The completion scripts' hidden helper: values that depend on the
    // project, one per line. It never fails loudly: a broken project completes nothing.
    if (name == "__complete") {
        return complete_values(rest);
    }
    // The Ninja backend's collate step for C++ modules (`build.module-scan = "p1689"`).
    if (name == "__ninja-dyndep") {
        ninja_gen::CollateOptions options;
        std::vector<std::string> args;
        for (const auto& arg : rest) {
            if (arg.starts_with('@')) {
                // Ninja's response file: one shell-quoted path per line.
                auto text = fs::read_file(arg.substr(1));
                if (!text) {
                    return forward_error(text);
                }
                std::size_t start = 0;
                while (start < text->size()) {
                    auto end = text->find('\n', start);
                    end = end == std::string::npos ? text->size() : end;
                    auto item = text->substr(start, end - start);
                    if (item.size() >= 2 && item.front() == '\'' && item.back() == '\'') {
                        item = item.substr(1, item.size() - 2);
                        for (std::size_t pos = 0; (pos = item.find("'\\''", pos)) != std::string::npos; ++pos) {
                            item.replace(pos, 4, "'");
                        }
                    }
                    if (!item.empty()) {
                        args.push_back(std::move(item));
                    }
                    start = end + 1;
                }
            } else {
                args.push_back(arg);
            }
        }
        for (std::size_t i = 0; i < args.size(); ++i) {
            const auto& arg = args[i];
            const bool has_value = i + 1 < args.size();
            if (arg == "--dd" && has_value) {
                options.dyndep = args[++i];
            } else if (arg == "--bmi-dir" && has_value) {
                options.bmi_dir = args[++i];
            } else if (arg == "--gcc") {
                options.gcc = true;
            } else if (arg == "--msvc") {
                options.msvc = true;
            } else if (arg == "--module" && has_value) {
                const auto& value = args[++i];
                const auto eq = value.find('=');
                if (eq == std::string::npos) {
                    return fail("usage: `--module NAME=BMI`");
                }
                options.prebuilt.emplace_back(value.substr(0, eq), value.substr(eq + 1));
            } else {
                options.scans.emplace_back(arg);
            }
        }
        if (options.dyndep.empty()) {
            return fail(
                "usage: `cx __ninja-dyndep --dd FILE --bmi-dir DIR [--gcc|--msvc] [--module NAME=BMI]... SCAN...` "
                "(the Ninja backend's collate step)");
        }
        return ninja_gen::collate(options).transform([] { return 0; });
    }
    // GCC's module mapper under the CMake backend: GCC runs it for each source that may import modules.
    if (name == "__gcc-mapper") {
        std::vector<std::pair<std::string, std::string>> prebuilt;
        for (const auto& arg : rest | std::views::drop(1)) {
            const auto eq = arg.find('=');
            if (eq == std::string::npos) {
                return fail("usage: `cx __gcc-mapper <MODMAP> [NAME=BMI]...` (GCC's module mapper)");
            }
            prebuilt.emplace_back(arg.substr(0, eq), arg.substr(eq + 1));
        }
        if (rest.empty()) {
            return fail("usage: `cx __gcc-mapper <MODMAP> [NAME=BMI]...` (GCC's module mapper)");
        }
        return std_module::serve_gcc_mapper(rest.front(), prebuilt).transform([] { return 0; });
    }
    // The Ninja backend's Windows rules, which have no POSIX tools.
    if (name == "__store-artifact") {
        if (rest.size() != 4) {
            return fail("usage: `cx __store-artifact <DIR> <NAME> <LIBRARY> <HEADER>`");
        }
        return ninja_gen::store_artifact(rest[0], rest[1], rest[2], rest[3]).transform([] { return 0; });
    }
    if (name == "__copy-file") {
        if (rest.size() != 2) {
            return fail("usage: `cx __copy-file <FROM> <TO>`");
        }
        return ninja_gen::copy_file(rest[0], rest[1]).transform([] { return 0; });
    }
    // The runner `cx target add` writes for Android targets.
    if (name == "__run-android") {
        if (rest.empty()) {
            return fail("usage: `cx __run-android <PROGRAM> [ARGS]...` (the runner of Android targets)");
        }
        const auto adb = process::find_program("adb");
        if (!adb) {
            return fail(
                "`adb` isn't in PATH; install Android's platform tools to run programs on a device or emulator");
        }
        return presets::run_android(*adb, rest[0], {rest.begin() + 1, rest.end()});
    }
    if (name == "help") {
        auto request = parse_help_request(rest);
        if (!request) {
            return forward_error(request);
        }
        if (request->format) {
            return print_reference(request->words, *request->format);
        }
        const auto& words = request->words;
        if (words.empty()) {
            print_main_help();
            return 0;
        }
        if (words[0] == "help") {
            std::print("{}", args::help(help_spec(), {}, true));
            return 0;
        }
        if (const auto* entry = find_builtin(words[0])) {
            // `cx help cache gc` is `cx cache gc --help`.
            std::print("{}", args::help(entry->spec, std::span{words}.subspan(1), true));
            return 0;
        }
        // `cx help <alias>` says what it stands for; `cx help <plugin>` asks the plugin.
        if (auto loaded = ensure_config(); !loaded) {
            return forward_error(loaded);
        }
        const auto builtins = builtin_names();
        auto alias = external::expand_alias(words[0], config::current(), builtins);
        if (!alias) {
            return forward_error(alias);
        }
        if (*alias) {
            std::string expansion;
            for (const auto& word : **alias) {
                expansion += (expansion.empty() ? "" : " ") + word;
            }
            std::println("`{}` is an alias for `cx {}`", words[0], expansion);
            return 0;
        }
        if (const auto program = external::find(words[0], external::search_dirs())) {
            return run_external(*program, {"--help"});
        }
        return std::unexpected(unknown_command(words[0]));
    }
    if (const auto* entry = find_builtin(name)) {
        return run_command(*entry, rest);
    }
    // Not built in: an alias, then a `cx-<name>` program.
    if (auto loaded = ensure_config(); !loaded) {
        return forward_error(loaded);
    }
    apply_config_color();
    if (allow_alias) {
        auto alias = external::expand_alias(name, config::current(), builtin_names());
        if (!alias) {
            return forward_error(alias);
        }
        if (*alias) {
            // The alias's own arguments come first, then the ones typed after it.
            std::vector<std::string> expanded{(*alias)->begin() + 1, (*alias)->end()};
            expanded.insert(expanded.end(), rest.begin(), rest.end());
            const auto& command = (*alias)->front();
            if (!std::ranges::contains(builtin_names(), command) && !external::find(command, external::search_dirs())) {
                return fail("the alias `{}` runs `{}`, which is not a command; see `cx --list`", name, command);
            }
            return run_named(command, expanded, false);
        }
    }
    if (const auto program = external::find(name, external::search_dirs())) {
        return run_external(*program, rest);
    }
    return std::unexpected(unknown_command(name));
}

Result<int> dispatch(const std::vector<std::string>& argv) {
    if (auto color = apply_color_option(argv); !color) {
        return forward_error(color);
    }
    // Global flags before the command.
    std::size_t i = 0;
    for (; i < argv.size() && argv[i].starts_with('-'); ++i) {
        const auto& a = argv[i];
        if (a == "--color") {
            ++i; // value already applied by apply_color_option
            continue;
        }
        if (a.starts_with("--color=")) {
            continue;
        }
        if (a == "-V" || a == "--version") {
            std::println("cx {}", kVersion);
            return 0;
        }
        if (a == "-h" || a == "--help") {
            print_main_help();
            return 0;
        }
        if (a == "--list") {
            return ensure_config().transform([] {
                apply_config_color();
                print_command_list();
                return 0;
            });
        }
        if (a == "-q" || a == "--quiet") {
            term::set_quiet(true);
        } else if (a == "--offline") {
            http::set_offline(true);
        } else if (a == "-v" || a == "--verbose") {
            term::set_verbose(true);
        } else {
            return fail_kind(ErrorKind::Usage, "unknown option `{}`; see `cx --help`", a);
        }
    }
    if (i == argv.size()) {
        print_main_help();
        return 2;
    }

    const std::vector<std::string> rest{argv.begin() + static_cast<std::ptrdiff_t>(i) + 1, argv.end()};
    return run_named(argv[i], rest, true);
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args{argv + 1, argv + argc};
    // A `#!/usr/bin/env -S cx run --script` line runs `cx run --script FILE ARGS...`: everything
    // after the file is the program's, even what looks like cx's options.
    const bool completing = !args.empty() && args.front() == "__complete";
    if (const auto run = std::ranges::find(args, "run"); run != args.end() && !completing) {
        const auto flag = std::find(run, args.end(), "--script");
        if (flag != args.end() && args.end() - flag > 2 && *(flag + 2) != "--") {
            args.insert(flag + 2, "--");
        }
    }
    // cx itself never throws; this only guards against the standard library
    // throwing (e.g. std::bad_alloc) so such failures still produce a message.
    try {
        std::optional<ErrorKind> failure;
        const int code = *dispatch(args).or_else([&](const Error& error) -> Result<int> {
            diagnostic::print(error);
            failure = error.kind();
            return exit_code(error.kind());
        });
        // With --message-format json, the last line says how the run ended, as the exit code does.
        if (messages::json_mode() && !completing) {
            messages::emit(messages::exited(code, failure ? kind_name(*failure) : code == 0 ? "success" : "other"));
        }
        // Cache bookkeeping never changes the command's result.
        if (auto flushed = cache::flush(); !flushed) {
            term::warn(std::format("could not record cache use: {}", flushed.error().message()));
        }
        // Nor does a completion script's lookup, which runs on every Tab.
        if (code == 0 && !completing && !std::ranges::contains(args, std::string{"cache"})) {
            cache::auto_gc();
        }
        return code;
    } catch (const std::exception& e) {
        term::error(std::format("internal error: {}", e.what()));
        return 1;
    }
}

std::vector<args::Command> command_table() { return command_specs(); }

int registry_main(int argc, char** argv) {
    const std::vector<std::string> args{argv + 1, argv + argc};
    // The same last-resort guard as main().
    try {
        return *registry::server::run(args).or_else([](const Error& error) -> Result<int> {
            diagnostic::print(error);
            return exit_code(error.kind());
        });
    } catch (const std::exception& e) {
        term::error(std::format("internal error: {}", e.what()));
        return 1;
    }
}

} // namespace cx::cli
