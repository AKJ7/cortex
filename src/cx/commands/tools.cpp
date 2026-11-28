#include "cx/commands/tools.hpp"

#include "cx/buildsys/provision.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <print>
#include <set>
#include <thread>
#include <vector>

namespace cx::tools {
namespace {

using std::filesystem::path;

constexpr std::array kExtensions{".c", ".cc", ".cpp", ".cxx", ".c++", ".h", ".hh", ".hpp", ".hxx", ".h++", ".inl",
                                 ".ipp", ".tpp"};

/// clang-format or clang-tidy: from PATH, or the release cx pins (see provision.hpp).
Result<path> require_llvm(provision::Tool tool) {
    return provision::require(tool).transform([](const provision::Located& found) { return found.program; });
}

} // namespace

bool has_config(const path& dir, std::string_view name) {
    for (auto current = dir;; current = current.parent_path()) {
        if (fs::exists(current / name)) {
            return true;
        }
        if (!current.has_parent_path() || current.parent_path() == current) {
            return false;
        }
    }
}

std::string regex_escape(std::string_view text) {
    std::string out;
    for (char c : text) {
        if (std::string_view{".^$|()[]{}*+?\\"}.find(c) != std::string_view::npos) {
            out += '\\';
        }
        out += c;
    }
    return out;
}

Result<std::vector<path>> package_files(const Manifest& m, const PackageLayout& layout) {
    std::set<path> files;
    for (std::string_view dir : {"include", "src", "tests", "examples", "benches"}) {
        auto listed = fs::list_files(m.root / dir, true);
        if (!listed) {
            return forward_error(listed);
        }
        for (const auto& f : *listed) {
            if (std::ranges::contains(kExtensions, f.extension().string())) {
                files.insert(f);
            }
        }
    }
    for (const auto& t : layout.targets) {
        files.insert(t.sources.begin(), t.sources.end());
    }
    return std::vector<path>{files.begin(), files.end()};
}

std::vector<path> translation_units(const PackageLayout& layout) {
    std::set<path> files{layout.library_sources.begin(), layout.library_sources.end()};
    for (const auto& t : layout.targets) {
        files.insert(t.sources.begin(), t.sources.end());
    }
    return {files.begin(), files.end()};
}

Result<FormatResult> format(const std::vector<path>& files, bool check, bool project_style) {
    return require_llvm(provision::Tool::ClangFormat).and_then([&](const path& tool) -> Result<FormatResult> {
        FormatResult result{.unformatted = {}, .files = files.size()};
        const std::vector<std::string> style{project_style ? std::string{"--style=file"}
                                                           : "--style=" + std::string{kDefaultStyle}};
        if (!check) {
            constexpr std::size_t kBatch = 64;
            for (std::size_t i = 0; i < files.size(); i += kBatch) {
                std::vector<std::string> argv{tool.string(), "-i"};
                argv.insert(argv.end(), style.begin(), style.end());
                for (std::size_t k = i; k < std::min(files.size(), i + kBatch); ++k) {
                    argv.push_back(files[k].string());
                }
                if (auto ran = process::run_checked(argv); !ran) {
                    return forward_error(ran);
                }
            }
            return result;
        }
        for (const auto& file : files) {
            std::vector<std::string> argv{tool.string()};
            argv.insert(argv.end(), style.begin(), style.end());
            argv.push_back(file.string());
            auto formatted = process::run_checked(argv, {.capture_stdout = true});
            auto current = fs::read_file(file);
            if (!formatted || !current) {
                return fail("could not run clang-format on `{}`", file.string());
            }
            if (formatted->stdout_text != *current) {
                result.unformatted.push_back(file);
            }
        }
        return result;
    });
}

Result<LintResult> lint(const std::vector<path>& files, const path& package_root, const path& build_dir, bool fix,
                        unsigned jobs) {
    return require_llvm(provision::Tool::ClangTidy).and_then([&](const path& tool) -> Result<LintResult> {
        std::vector<std::string> base{tool.string(), "-p", build_dir.string(), "--quiet",
                                      // Findings in the package's own headers, never in dependencies'.
                                      "--header-filter=^" + regex_escape(package_root.generic_string()) + "/"};
        if (!has_config(package_root, ".clang-tidy")) {
            base.push_back("--checks=" + std::string{kDefaultChecks});
        }
        if (fix) {
            base.emplace_back("--fix");
        }
        // One clang-tidy per translation unit, `jobs` at a time; output is printed in order.
        std::vector<Result<process::Output>> outputs(files.size(), Result<process::Output>{fail("not run")});
        std::atomic<std::size_t> next{0};
        {
            // std::thread, not std::jthread: Apple's libc++ only has jthread behind -fexperimental-library.
            std::vector<std::thread> workers;
            const auto count = std::max(1U, std::min<unsigned>(jobs, static_cast<unsigned>(files.size())));
            for (unsigned w = 0; w < count; ++w) {
                workers.emplace_back([&] {
                    for (std::size_t i = next++; i < files.size(); i = next++) {
                        auto argv = base;
                        argv.push_back(files[i].string());
                        outputs[i] = process::run(argv, {.capture_stdout = true});
                    }
                });
            }
            for (auto& worker : workers) {
                worker.join();
            }
        }
        LintResult result;
        for (std::size_t i = 0; i < files.size(); ++i) {
            if (!outputs[i]) {
                return forward_error(outputs[i]);
            }
            const auto& text = outputs[i]->stdout_text;
            std::print("{}", text);
            for (std::size_t pos = 0; (pos = text.find(": warning: ", pos)) != std::string::npos; ++pos) {
                ++result.warnings;
            }
            for (std::size_t pos = 0; (pos = text.find(": error: ", pos)) != std::string::npos; ++pos) {
                ++result.errors;
            }
            if (!outputs[i]->ok() && text.empty()) {
                ++result.errors; // e.g. no compile command for the file
            }
        }
        std::fflush(stdout);
        return result;
    });
}

Result<void> open_in_browser(const path& file) {
#if defined(_WIN32)
    const std::vector<std::string> argv{"explorer", file.string()};
#elif defined(__APPLE__)
    const std::vector<std::string> argv{"open", file.string()};
#else
    const std::vector<std::string> argv{"xdg-open", file.string()};
#endif
    if (!process::find_program(argv[0])) {
        return fail("could not open `{}`: `{}` was not found", file.string(), argv[0]);
    }
    return process::run(argv).transform([](const process::Output&) {});
}

} // namespace cx::tools
