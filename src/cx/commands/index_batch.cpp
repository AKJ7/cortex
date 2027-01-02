/**
 * @file index_batch.cpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx index check` for many versions: several at once, and only those whose result could be another.
 *
 * With several jobs, each check is a cx of its own, which writes to a log file. A version that passes is
 * remembered in `<cache>/index-checks/` under its fingerprint. That is one machine's memory; `checks.toml` in
 * the index is for people, and says nothing about what a result depended on.
 */
#include "cx/commands/index_tools.hpp"

#include "cx/buildsys/cache.hpp"
#include "cx/buildsys/toolchain.hpp"
#include "cx/commands/index_container.hpp"
#include "cx/commands/index_files.hpp"
#include "cx/config/config.hpp"
#include "cx/formats/sha256.hpp"
#include "cx/formats/toml.hpp"
#include "cx/project/manifest.hpp"
#include "cx/registry/checks.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"
#include "cx/support/time.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace cx::index_tools {
namespace {

using registry::IndexVersion;
using std::filesystem::path;

/// Collects what a fingerprint covers. Every part has a name and a length, so that no two sets of parts are
/// the same text.
class Parts {
public:
    void add(std::string_view name, std::string_view value) {
        text_ += std::format("{} {}\n{}\n", name, value.size(), value);
    }
    [[nodiscard]] std::string hash() const { return sha256_hex(text_); }

private:
    std::string text_;
};

/// An entry and its overlay files as they are now; one that isn't what the entry says makes the check fail.
Result<void> add_version(Parts& parts, const path& index, const std::string& name, const IndexVersion& entry) {
    parts.add("entry " + name, registry::serialize_index_version(entry));
    for (const auto& [file, _] : entry.overlay) {
        auto text = fs::read_file(overlay_dir(index, name, entry) / file);
        if (!text) {
            return forward_error(text);
        }
        parts.add("overlay " + file, *text);
    }
    return {};
}

/// The compilers a check's builds use here, with their versions; nullopt when cx can't tell.
std::optional<std::string> compiler_identity(const CheckOptions& options) {
    std::string out;
    // Flags and search paths of the environment reach every build.
    static constexpr std::array kVariables{"CC",
                                           "CXX",
                                           "CFLAGS",
                                           "CXXFLAGS",
                                           "CPPFLAGS",
                                           "LDFLAGS",
                                           "CPATH",
                                           "C_INCLUDE_PATH",
                                           "LIBRARY_PATH",
                                           "CPLUS_INCLUDE_PATH",
                                           "CMAKE_PREFIX_PATH",
                                           "PKG_CONFIG_PATH",
                                           "CX_BUILD_BACKEND",
                                           "CX_UNITY"};
    for (const auto* name : kVariables) {
        if (const char* value = std::getenv(name); value != nullptr) {
            out += std::format("{}={}\n", name, value);
        }
    }
    if (options.isolated) {
        const auto container = open_container(options.image);
        return container ? std::optional{out + container->id} : std::nullopt;
    }
    const auto toolchain =
        resolve_toolchain(Manifest{}, config::current(), options.target, compilers::Fetch::CachedOnly);
    if (!toolchain) {
        return std::nullopt;
    }
    for (const auto& argument : toolchain->cmake_args()) {
        out += argument + "\n";
    }
    const bool own_file = toolchain->toolchain_file.has_value();
    if (own_file) {
        const auto text = fs::read_file(*toolchain->toolchain_file);
        if (!text) {
            return std::nullopt;
        }
        out += *text;
    }
    for (const auto& compiler : {toolchain->cc ? toolchain->cc : default_c_compiler(),
                                 toolchain->cxx ? toolchain->cxx : default_cxx_compiler()}) {
        if (!compiler) {
            if (own_file) {
                continue; // the file names them
            }
            return std::nullopt;
        }
        out += compiler->string() + "\n";
        if (const auto stem = compiler->stem().string(); stem == "cl") {
            continue; // its directory has the version
        }
        const auto said =
            process::run({compiler->string(), "--version"}, {.capture_stdout = true, .silence_stderr = true});
        if (!said || !said->ok()) {
            return std::nullopt;
        }
        out += said->stdout_text;
    }
    return out;
}

Result<path> passes_dir() {
    return fs::cache_dir().transform([](const path& cache) { return cache / "index-checks"; });
}

/// Whether a version with this fingerprint passed.
bool passed_before(const std::string& fingerprint) {
    const auto dir = passes_dir();
    if (!dir || !fs::is_regular_file(*dir / fingerprint)) {
        return false;
    }
    cache::touch(*dir / fingerprint);
    return true;
}

Result<void> remember(const std::string& fingerprint, const CheckOptions& options) {
    return passes_dir().and_then([&](const path& dir) {
        return fs::write_file(dir / fingerprint,
                              std::format("# `cx index check` passed.\nname = {}\nversion = {}\nchecked = {}\n",
                                          toml::quote(options.name), toml::quote(options.version.to_string()),
                                          toml::quote(time::format_rfc3339(time::now()))));
    });
}

std::string label_of(const CheckOptions& options) {
    return std::format("`{}` {}{}", options.name, options.version,
                       options.target ? " for " + *options.target : std::string{});
}

/// The command line of a cx that checks one version.
std::vector<std::string> command_of(const CheckOptions& options, const path& self, const path& index) {
    std::vector<std::string> out{self.string(), "index", "check", "--index", index.string()};
    for (const auto& profile : options.profiles) {
        out.insert(out.end(), {"--profile", profile});
    }
    if (options.target) {
        out.insert(out.end(), {"--target", *options.target});
    }
    if (options.header) {
        out.push_back("--header=" + *options.header);
    }
    for (const auto& [on, flag] : {std::pair{options.feature_sets, "--feature-sets"},
                                   {options.link_all, "--link-all"},
                                   {options.isolated, "--isolated"}}) {
        if (on) {
            out.emplace_back(flag);
        }
    }
    if (options.image) {
        out.push_back("--image=" + *options.image);
    }
    out.push_back(std::format("{}@{}", options.name, options.version));
    return out;
}

/// Runs checks side by side. Each thread starts one cx after the other; only these threads' messages and the
/// counts are shared.
class Parallel {
public:
    Parallel(const BatchOptions& options, BatchResult& result, path self)
        : options_(options), result_(result), self_(std::move(self)) {}

    Result<void> run(const std::vector<CheckOptions>& checks) {
        const auto jobs = std::min(options_.jobs, checks.size());
        const auto cores = std::max<std::size_t>(1, std::thread::hardware_concurrency());
        build_jobs_ = std::to_string(std::max<std::size_t>(1, cores / std::max<std::size_t>(1, jobs)));
        if (auto made = fs::create_directories(options_.logs); !made) {
            return made;
        }
        // std::thread, not std::jthread: Apple's libc++ only has jthread behind -fexperimental-library.
        std::vector<std::thread> threads;
        for (std::size_t i = 0; i < jobs; ++i) {
            threads.emplace_back([&] {
                for (auto at = next_++; at < checks.size(); at = next_++) {
                    one(checks[at]);
                }
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }
        return problem_ ? Result<void>{std::unexpected(std::move(*problem_))} : Result<void>{};
    }

private:
    const BatchOptions& options_;
    BatchResult& result_;
    path self_;
    std::string build_jobs_;
    std::atomic<std::size_t> next_{0};
    std::mutex mutex_;
    std::optional<Error> problem_;

    void one(const CheckOptions& check) {
        const auto platform = check_platform(check.target);
        const auto log = options_.logs / std::format("{}-{}{}.log", package_file_name(check.name), check.version,
                                                     check.target ? "-" + *check.target : "");
        const auto start = std::chrono::steady_clock::now();
        {
            const std::scoped_lock lock{mutex_};
            term::status("Checking", "{} v{} on {}", check.name, check.version, platform);
        }
        bool ok = false;
        {
            std::ofstream file{log, std::ios::binary | std::ios::trunc};
            // Its exit code says enough, and its output why.
            const auto ran = process::run(command_of(check, self_, check.index),
                                          {.on_output = [&](std::string_view text) { file << text << std::flush; },
                                           .env = {{"CX_INDEX_CHECK_BUILD_JOBS", build_jobs_}}});
            if (!ran) {
                file << ran.error().message() << '\n';
            }
            ok = ran && ran->ok();
        }
        const auto seconds =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start).count();
        const std::scoped_lock lock{mutex_};
        if (ok) {
            ++result_.passed;
            term::status("Passed", "{} v{} on {} ({} s)", check.name, check.version, platform, seconds);
        } else {
            result_.failed.push_back(label_of(check));
            term::status("Failed", "{} v{} on {} (log: {})", check.name, check.version, platform, log.string());
        }
        if (auto recorded = record(options_, check, ok); !recorded && !problem_) {
            problem_ = recorded.error();
        }
    }

public:
    static Result<void> record(const BatchOptions& options, const CheckOptions& check, bool ok) {
        if (!options.record) {
            return {};
        }
        return registry::record_check(check.index, {.name = check.name,
                                                    .version = check.version.to_string(),
                                                    .platform = check_platform(check.target),
                                                    .ok = ok,
                                                    .checked = time::now()});
    }
};

} // namespace

Result<std::string> check_fingerprint(const CheckOptions& options, const CheckSetup& setup) {
    if (setup.compiler.empty()) {
        return fail("the compiler isn't known");
    }
    Parts parts;
    parts.add("format", "1");
    parts.add("cx", setup.cx_version);
    parts.add("compiler", setup.compiler);
    parts.add("platform", setup.platform);
    for (const auto& profile : options.profiles) {
        parts.add("profile", profile);
    }
    parts.add("target", options.target.value_or(""));
    parts.add(options.header ? "header" : "no header", options.header.value_or(""));
    parts.add("feature sets", options.feature_sets ? "yes" : "no");
    parts.add("link all", options.link_all ? "yes" : "no");
    parts.add("isolated", options.isolated ? "yes" : "no");
    parts.add("image", options.image.value_or(""));
    auto versions = versions_of(options.index, options.name);
    if (!versions) {
        return forward_error(versions);
    }
    const auto entry = std::ranges::find(*versions, options.version, &IndexVersion::version);
    if (entry == versions->end()) {
        return fail("`{}` {} is not in the index", options.name, options.version);
    }
    if (auto added = add_version(parts, options.index, options.name, *entry); !added) {
        return forward_error(added);
    }
    std::set<std::string> seen;
    std::set<std::string> pending;
    for (const auto& dep : entry->dependencies) {
        pending.insert(dep.name);
    }
    while (!pending.empty()) {
        const auto name = pending.extract(pending.begin()).value();
        if (!seen.insert(name).second) {
            continue;
        }
        auto all = versions_of(options.index, name);
        if (!all) {
            return forward_error(all);
        }
        parts.add("package", name);
        for (const auto& version : *all) {
            if (auto added = add_version(parts, options.index, name, version); !added) {
                return forward_error(added);
            }
            for (const auto& dep : version.dependencies) {
                pending.insert(dep.name);
            }
        }
    }
    return parts.hash();
}

Result<BatchResult> check_all(const BatchOptions& options) {
    BatchResult result;
    // Once per target: asking a compiler for its version takes longer than all the rest.
    std::map<std::string, CheckSetup> setups;
    const auto fingerprint = [&](const CheckOptions& check) -> std::optional<std::string> {
        const auto [setup, added] = setups.try_emplace(check.target.value_or(""));
        if (added) {
            setup->second = {.compiler = compiler_identity(check).value_or(""),
                             .platform = check_platform(check.target),
                             .cx_version = CX_VERSION};
        }
        const auto hash = check_fingerprint(check, setup->second);
        return hash ? std::optional{*hash} : std::nullopt;
    };
    std::vector<CheckOptions> checks;
    for (const auto& check : options.checks) {
        if (options.resume) {
            if (const auto hash = fingerprint(check); hash && passed_before(*hash)) {
                ++result.skipped;
                continue;
            }
        }
        checks.push_back(check);
    }
    if (result.skipped > 0) {
        term::status("Skipping", "{} package{} that passed and {} changed", result.skipped,
                     result.skipped == 1 ? "" : "s", result.skipped == 1 ? "hasn't" : "haven't");
    }
    if (options.jobs > 1 && checks.size() > 1) {
        auto self = process::current_executable();
        if (!self) {
            return forward_error(self);
        }
        // Each cx remembers its own pass.
        if (auto ran = Parallel{options, result, std::move(*self)}.run(checks); !ran) {
            return forward_error(ran);
        }
        std::ranges::sort(result.failed);
        return result;
    }
    for (const auto& check : checks) {
        // Before the check: an entry that is edited meanwhile hasn't passed.
        const auto hash = fingerprint(check);
        auto ok = index_tools::check(check);
        if (!ok) {
            return forward_error(ok);
        }
        if (auto recorded = Parallel::record(options, check, *ok); !recorded) {
            return forward_error(recorded);
        }
        if (!*ok) {
            result.failed.push_back(label_of(check));
            continue;
        }
        ++result.passed;
        if (hash) {
            if (auto kept = remember(*hash, check); !kept) {
                term::warn(std::format("the result won't be remembered: {}", kept.error().message()));
            }
        }
    }
    return result;
}

} // namespace cx::index_tools
