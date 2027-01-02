/**
 * @file source_scan.cpp
 *
 * @copyright Copyright (C) 2027 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading targets, headers and the license out of an upstream project's sources.
 */
#include "cx/registry/source_scan.hpp"

#include "cx/formats/sha256.hpp"
#include "cx/project/importer.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <map>
#include <ranges>
#include <set>
#include <tuple>

namespace cx::registry {
namespace {

using std::filesystem::path;

/// Limits for reading a project: a file that includes itself must not keep cx busy.
constexpr std::size_t kMaxFiles = 400;
constexpr int kMaxDepth = 24;
constexpr std::size_t kMaxValue = 4096;
constexpr std::size_t kMaxCandidates = 5;

std::string lower(std::string_view text) {
    std::string out;
    for (const char c : text) {
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

/// Only the letters and digits, in lowercase: `nlohmann_json` is `nlohmannjson`.
std::string plain(std::string_view text) {
    std::string out;
    for (const char c : lower(text)) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0) {
            out += c;
        }
    }
    return out;
}

/// A directory whose targets aren't the package: tests, examples, tools, and libraries it bundles.
bool is_side_directory(std::string_view name) {
    static constexpr std::array<std::string_view, 30> kSide{
        "test",      "tests", "testing",      "unittest",   "unittests",  "example",    "examples", "sample",
        "samples",   "demo",  "demos",        "bench",      "benchmark",  "benchmarks", "fuzz",     "fuzzing",
        "doc",       "docs",  "tools",        "tutorial",   "thirdparty", "3rdparty",   "extern",   "external",
        "externals", "deps",  "dependencies", "submodules", "vendor",     "contrib"};
    return std::ranges::contains(kSide, plain(name));
}

/// How CMake writes versions: `3.10...3.28`. Nullopt for anything that isn't two numbers.
std::optional<std::pair<int, int>> cmake_version(std::string_view text) {
    const auto dot = text.find('.');
    if (dot == std::string_view::npos) {
        return std::nullopt;
    }
    const auto number = [](std::string_view digits) -> std::optional<int> {
        int out = 0;
        const auto end = std::from_chars(digits.data(), digits.data() + digits.size(), out);
        return end.ec == std::errc{} && end.ptr != digits.data() ? std::optional{out} : std::nullopt;
    };
    const auto major = number(text.substr(0, dot));
    const auto minor = number(text.substr(dot + 1));
    return major && minor ? std::optional{std::pair{*major, *minor}} : std::nullopt;
}

struct Library {
    FoundTarget target;
    /** STATIC, SHARED, ... or "" when BUILD_SHARED_LIBS decides. */
    std::string type;
    /** What an ALIAS stands for. */
    std::string aliased;
};

/// Reads a project's CMake files for the libraries they declare. Every branch of an `if()` counts, since
/// nothing is evaluated.
class TargetScanner {
public:
    explicit TargetScanner(path root) : root_(std::move(root)) {}

    void directory(const path& dir, int depth) {
        const auto outer = variables_;
        variables_["CMAKE_CURRENT_SOURCE_DIR"] = dir.generic_string();
        file(dir / "CMakeLists.txt", dir, depth);
        variables_ = outer; // a subdirectory has a scope of its own
    }

    [[nodiscard]] const std::vector<Library>& libraries() const { return libraries_; }
    [[nodiscard]] const std::string& project() const { return project_; }
    [[nodiscard]] const std::optional<std::pair<std::string, int>>& old_minimum() const { return old_minimum_; }
    /** Whether there is a library whose name cx couldn't work out. */
    [[nodiscard]] bool unnamed() const { return unnamed_; }

private:
    path root_;
    std::map<std::string, std::string> variables_;
    std::vector<Library> libraries_;
    std::set<path> seen_;
    std::string project_;
    std::optional<std::pair<std::string, int>> old_minimum_;
    bool unnamed_ = false;

    /// `${NAME}` with what is known; what isn't stays, and marks the text as unusable.
    [[nodiscard]] std::string expand(std::string text) const {
        for (std::size_t at = 0; (at = text.find("${", at)) != std::string::npos;) {
            const auto end = text.find('}', at);
            if (end == std::string::npos) {
                break;
            }
            const auto known = variables_.find(text.substr(at + 2, end - at - 2));
            if (known == variables_.end() || text.size() + known->second.size() > kMaxValue) {
                at = end;
                continue;
            }
            // Values are expanded already when they are stored.
            text.replace(at, end + 1 - at, known->second);
            at += known->second.size();
        }
        return text;
    }

    static bool usable(std::string_view name) {
        return !name.empty() && !name.contains('$') && !name.contains('@') && !name.contains(';') &&
               !name.contains(' ');
    }

    [[nodiscard]] bool inside(const path& p) const {
        const auto relative = p.lexically_normal().lexically_relative(root_);
        return !relative.empty() && *relative.begin() != "..";
    }

    void file(const path& p, const path& dir, int depth) {
        if (depth > kMaxDepth || seen_.size() >= kMaxFiles || !seen_.insert(p.lexically_normal()).second) {
            return;
        }
        const auto commands =
            fs::read_file(p).and_then([](const std::string& text) { return importer::tokenize_cmake(text); });
        if (!commands) {
            return;
        }
        int definitions = 0; // inside function() and macro(), whose names depend on their callers
        int conditions = 0;
        for (const auto& command : *commands) {
            if (command.name == "function" || command.name == "macro") {
                ++definitions;
            } else if (command.name == "endfunction" || command.name == "endmacro") {
                definitions = std::max(0, definitions - 1);
            } else if (command.name == "if") {
                ++conditions;
            } else if (command.name == "endif") {
                conditions = std::max(0, conditions - 1);
            } else if (definitions == 0) {
                std::vector<std::string> words;
                for (const auto& argument : command.arguments) {
                    words.push_back(expand(argument.text));
                }
                if (!words.empty()) {
                    run(command.name, words, command.line, p, dir, conditions > 0, depth);
                }
            }
        }
    }

    void run(const std::string& name, const std::vector<std::string>& words, int line, const path& from,
             const path& dir, bool conditional, int depth) {
        if (name == "set") {
            set(words, conditional);
        } else if (name == "project") {
            variables_["PROJECT_NAME"] = words.front();
            variables_["PROJECT_SOURCE_DIR"] = dir.generic_string();
            if (project_.empty()) {
                project_ = words.front();
                variables_["CMAKE_PROJECT_NAME"] = words.front();
                variables_["CMAKE_SOURCE_DIR"] = dir.generic_string();
            }
        } else if (name == "cmake_minimum_required" && dir == root_ && words.size() >= 2 && words[0] == "VERSION" &&
                   !old_minimum_) {
            const auto range = words[1].find("...");
            const auto low = cmake_version(words[1].substr(0, range));
            const auto high =
                range == std::string::npos ? std::nullopt : cmake_version(std::string_view{words[1]}.substr(range + 3));
            constexpr std::pair kOldest{3, 5}; // what CMake 4 still accepts
            if (low && *low < kOldest && (!high || *high < kOldest)) {
                old_minimum_ = {words[1], line};
            }
        } else if (name == "add_subdirectory") {
            const auto sub = (path{words[0]}.is_absolute() ? path{words[0]} : dir / words[0]).lexically_normal();
            const auto relative = sub.lexically_relative(root_);
            if (usable(words[0]) && inside(sub) &&
                std::ranges::none_of(relative, [](const path& part) { return is_side_directory(part.string()); })) {
                directory(sub, depth + 1);
            }
        } else if (name == "include") {
            const auto included = (path{words[0]}.is_absolute() ? path{words[0]} : dir / words[0]).lexically_normal();
            if (usable(words[0]) && inside(included) && fs::is_regular_file(included)) {
                file(included, dir, depth + 1);
            }
        } else if (name == "add_library" && !usable(words[0])) {
            unnamed_ = true;
        } else if (name == "add_library") {
            Library library{
                .target = {.name = words[0], .file = from.lexically_relative(root_).generic_string(), .line = line},
                .type = {},
                .aliased = {}};
            static constexpr std::array<std::string_view, 7> kTypes{"STATIC",    "SHARED", "MODULE", "OBJECT",
                                                                    "INTERFACE", "ALIAS",  "UNKNOWN"};
            if (words.size() > 1 && std::ranges::contains(kTypes, words[1])) {
                library.type = words[1];
            }
            if (std::ranges::contains(words, "IMPORTED")) {
                return; // somebody else's library
            }
            if (library.type == "ALIAS") {
                library.aliased = words.size() > 2 ? words[2] : "";
            }
            libraries_.push_back(std::move(library));
        }
    }

    void set(const std::vector<std::string>& words, bool conditional) {
        std::string value;
        for (const auto& word : words | std::views::drop(1)) {
            if (word == "CACHE" || word == "PARENT_SCOPE") {
                break;
            }
            value += (value.empty() ? "" : ";") + word;
        }
        const auto known = variables_.find(words.front());
        if (conditional && known != variables_.end() && known->second != value) {
            variables_.erase(known); // one or the other: a name made of it would be a guess
        } else if (value.size() <= kMaxValue) {
            variables_[words.front()] = std::move(value);
        }
    }
};

/// Whether a target's own name says that it is for something else than using the library.
bool is_side_target(std::string_view name) {
    const auto text = lower(name);
    return std::ranges::any_of(std::array<std::string_view, 9>{"shared", "test", "example", "bench", "mock", "fuzz",
                                                               "_obj", "-obj", "objects"},
                               [&](std::string_view part) { return text.contains(part); });
}

/// How well a target fits the package: 3 for its name, 2 for a variant of it, 1 for its namespace.
int fit(std::string_view target, const std::set<std::string>& names) {
    const auto colons = target.rfind("::");
    const auto last = plain(colons == std::string_view::npos ? target : target.substr(colons + 2));
    if (names.contains(last)) {
        return 3;
    }
    for (std::string_view suffix : {"static", "lib", "a", "s"}) {
        if (last.ends_with(suffix) && names.contains(last.substr(0, last.size() - suffix.size()))) {
            return 2;
        }
    }
    return colons != std::string_view::npos && names.contains(plain(target.substr(0, colons))) ? 1 : 0;
}

/// A package's name as its targets and headers may spell it: with and without `lib`.
std::set<std::string> spellings(std::string_view name) {
    const auto base = plain(name);
    std::set<std::string> out{base, "lib" + base};
    if (base.starts_with("lib") && base.size() > 3) {
        out.insert(base.substr(3));
    }
    out.erase("");
    out.erase("lib");
    return out;
}

// --- licenses -----------------------------------------------------------------------

/// Words of a license in normalized form; `*` stands for a few words, such as the name of a copyright holder.
struct LicenseText {
    std::string_view id;
    std::string_view words;
};

constexpr std::size_t kMaxTitle = 12;    // words before the license's own, such as its name
constexpr std::size_t kMaxWildcard = 20; // words a `*` stands for

constexpr std::array<LicenseText, 7> kLicenses{{
    {"MIT",
     "permission is hereby granted free of charge to any person obtaining a copy of this software and associated "
     "documentation files the software to deal in the software without restriction including without limitation the "
     "rights to use copy modify merge publish distribute sublicense and or sell copies of the software and to permit "
     "persons to whom the software is furnished to do so subject to the following conditions the above copyright "
     "notice and this permission notice shall be included in all copies or substantial portions of the software the "
     "software is provided as is without warranty of any kind express or implied including but not limited to the "
     "warranties of merchantability fitness for a particular purpose and noninfringement in no event shall * be "
     "liable for any claim damages or other liability whether in an action of contract tort or otherwise arising from "
     "out of or in connection with the software or the use or other dealings in the software"},
    {"BSD-3-Clause",
     "redistribution and use in source and binary forms with or without modification are permitted provided that the "
     "following conditions are met 1 redistributions of source code must retain the above copyright notice this list "
     "of conditions and the following disclaimer 2 redistributions in binary form must reproduce the above copyright "
     "notice this list of conditions and the following disclaimer in the documentation and or other materials "
     "provided with the distribution 3 neither the name * may be used to endorse or promote products derived from "
     "this software without specific prior written permission this software is provided by * as is and any express or "
     "implied warranties including but not limited to the implied warranties of merchantability and fitness for a "
     "particular purpose are disclaimed in no event shall * be liable for any direct indirect incidental special "
     "exemplary or consequential damages including but not limited to procurement of substitute goods or services loss "
     "of use data or profits or business interruption however caused and on any theory of liability whether in "
     "contract strict liability or tort including negligence or otherwise arising in any way out of the use of this "
     "software even if advised of the possibility of such damage"},
    {"BSD-2-Clause",
     "redistribution and use in source and binary forms with or without modification are permitted provided that the "
     "following conditions are met 1 redistributions of source code must retain the above copyright notice this list "
     "of conditions and the following disclaimer 2 redistributions in binary form must reproduce the above copyright "
     "notice this list of conditions and the following disclaimer in the documentation and or other materials "
     "provided with the distribution this software is provided by * as is and any express or implied warranties "
     "including but not limited to the implied warranties of merchantability and fitness for a particular purpose are "
     "disclaimed in no event shall * be liable for any direct indirect incidental special exemplary or consequential "
     "damages including but not limited to procurement of substitute goods or services loss of use data or profits or "
     "business interruption however caused and on any theory of liability whether in contract strict liability or tort "
     "including negligence or otherwise arising in any way out of the use of this software even if advised of the "
     "possibility of such damage"},
    {"BSL-1.0",
     "permission is hereby granted free of charge to any person or organization obtaining a copy of the software and "
     "accompanying documentation covered by this license the software to use reproduce display distribute execute and "
     "transmit the software and to prepare derivative works of the software and to permit third parties to whom the "
     "software is furnished to do so all subject to the following the copyright notices in the software and this "
     "entire statement including the above license grant this restriction and the following disclaimer must be "
     "included in all copies of the software in whole or in part and all derivative works of the software unless such "
     "copies or derivative works are solely in the form of machine executable object code generated by a source "
     "language processor the software is provided as is without warranty of any kind express or implied including but "
     "not limited to the warranties of merchantability fitness for a particular purpose title and non infringement in "
     "no event shall the copyright holders or anyone distributing the software be liable for any damages or other "
     "liability whether in contract tort or otherwise arising from out of or in connection with the software or the "
     "use or other dealings in the software"},
    {"Zlib",
     "this software is provided as is without any express or implied warranty in no event will the * be held liable "
     "for any damages arising from the use of this software permission is granted to anyone to use this software for "
     "any purpose including commercial applications and to alter it and redistribute it freely subject to the "
     "following restrictions 1 the origin of this software must not be misrepresented you must not claim that you "
     "wrote the original software if you use this software in a product an acknowledgment in the product documentation "
     "would be appreciated but is not required 2 altered source versions must be plainly marked as such and must not "
     "be misrepresented as being the original software 3 this notice may not be removed or altered from any source "
     "distribution"},
    {"ISC",
     "permission to use copy modify and or distribute this software for any purpose with or without fee is hereby "
     "granted provided that the above copyright notice and this permission notice appear in all copies the software is "
     "provided as is and * disclaims all warranties with regard to this software including all implied warranties of "
     "merchantability and fitness in no event shall * be liable for any special direct indirect or consequential "
     "damages or any damages whatsoever resulting from loss of use data or profits whether in an action of contract "
     "negligence or other tortious action arising out of or in connection with the use or performance of this "
     "software"},
    {"Unlicense",
     "this is free and unencumbered software released into the public domain anyone is free to copy modify publish use "
     "compile sell or distribute this software either in source code form or as a compiled binary for any purpose "
     "commercial or non commercial and by any means in jurisdictions that recognize copyright laws the author or "
     "authors of this software dedicate any and all copyright interest in the software to the public domain we make "
     "this dedication for the benefit of the public at large and to the detriment of our heirs and successors we "
     "intend this dedication to be an overt act of relinquishment in perpetuity of all present and future rights to "
     "this software under copyright law the software is provided as is without warranty of any kind express or implied "
     "including but not limited to the warranties of merchantability fitness for a particular purpose and "
     "noninfringement in no event shall the authors be liable for any claim damages or other liability whether in an "
     "action of contract tort or otherwise arising from out of or in connection with the software or the use or other "
     "dealings in the software"},
}};

/// Licenses too long to write out: the SHA-256 of the normalized words from `begin` up to `end`, and how much
/// may follow: how to apply the license, which some projects fill in.
struct LongLicense {
    std::string_view id;
    std::string_view begin;
    std::string_view end;
    std::string_view sha256;
    /** How much of the same text may come after `end`, in words. */
    std::size_t max_rest;
};
constexpr std::array<LongLicense, 2> kLongLicenses{{
    {"Apache-2.0", "terms and conditions for use reproduction", "end of terms and conditions",
     "f7f06cb4224881ac9986dc0a56633e3467a943381de5ff100c8c78ea89cc746f", 220},
    {"MPL-2.0", "1 definitions 1 1 contributor", "exhibit a source code form license notice",
     "fa31bb5fe4dacb07f1a4ad162be58edb552e9a96a500b68e081943eb2d3cfec5", 120},
}};

/// A line that only says whose copyright it is.
bool is_copyright_line(std::string_view line) {
    if (line == "all rights reserved" || line == "all rights reserved.") {
        return true;
    }
    if (!line.starts_with("copyright") && !line.starts_with("(c)") && !line.starts_with("\u00a9")) {
        return false;
    }
    // "copyright notice, this list of conditions" is part of a license, so it takes a year or a sign.
    const auto digits = [&] {
        for (std::size_t i = 0; i + 4 <= line.size(); ++i) {
            const auto year = line.substr(i, 4);
            if ((year.starts_with("19") || year.starts_with("20")) &&
                std::isdigit(static_cast<unsigned char>(year[2])) &&
                std::isdigit(static_cast<unsigned char>(year[3]))) {
                return true;
            }
        }
        return false;
    };
    return line.contains("(c)") || line.contains("\u00a9") || line.contains("year") || line.contains("yyyy") ||
           digits();
}

std::vector<std::string> license_words(std::string_view text) {
    std::vector<std::string> out;
    for (const auto part : text | std::views::split('\n')) {
        auto line = lower(std::string_view{part.begin(), part.end()});
        constexpr std::string_view kMargin = " \t\r#*/;-";
        const auto first = line.find_first_not_of(kMargin);
        if (first == std::string::npos) {
            continue;
        }
        line = line.substr(first, line.find_last_not_of(kMargin) + 1 - first);
        if (is_copyright_line(line)) {
            continue;
        }
        std::string word;
        for (const char c : line + " ") {
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
                word += c;
            } else if (!word.empty()) {
                out.push_back(std::move(word));
                word.clear();
            }
        }
    }
    return out;
}

/// Whether `words` from `at` are exactly the pattern, to their end.
bool matches(const std::vector<std::string>& words, std::size_t at, const std::vector<std::string_view>& pattern) {
    for (std::size_t p = 0; p < pattern.size(); ++p) {
        if (pattern[p] != "*") {
            if (at >= words.size() || words[at] != pattern[p]) {
                return false;
            }
            ++at;
            continue;
        }
        // The next two words of the pattern end what `*` stands for.
        std::size_t skipped = 0;
        while (at + 1 < words.size() && skipped <= kMaxWildcard &&
               (words[at] != pattern[p + 1] || words[at + 1] != pattern[p + 2])) {
            ++at;
            ++skipped;
        }
        if (skipped == 0 || skipped > kMaxWildcard) {
            return false;
        }
    }
    return at == words.size();
}

} // namespace

CMakeFacts scan_cmake(const path& dir, std::string_view package) {
    CMakeFacts out;
    const auto root = dir.lexically_normal();
    out.project = fs::is_regular_file(root / "CMakeLists.txt");
    if (!out.project) {
        return out;
    }
    TargetScanner scanner{root};
    scanner.directory(root, 0);
    out.old_minimum = scanner.old_minimum();

    // A name is usable when one of its declarations makes a library that can be linked statically.
    std::set<std::string> linkable;
    std::set<std::string> shared;
    for (const auto& library : scanner.libraries()) {
        if (library.type != "SHARED" && library.type != "MODULE" && library.type != "OBJECT" &&
            library.type != "ALIAS") {
            linkable.insert(library.target.name);
        } else if (library.type == "SHARED") {
            shared.insert(library.target.name);
        }
    }
    auto names = spellings(package_base_name(package));
    names.merge(spellings(scanner.project()));
    struct Candidate {
        FoundTarget target;
        int fit = 0;
        bool scoped = false;
        /** It can also be a shared library, depending on an option. */
        bool shared = false;

        [[nodiscard]] int score() const { return 2 * fit + (scoped ? 1 : 0); }
    };
    std::vector<Candidate> candidates;
    std::set<std::string> aliased;
    std::set<std::string> seen;
    for (const auto& library : scanner.libraries()) {
        const bool alias = library.type == "ALIAS";
        const auto& real = alias ? library.aliased : library.target.name;
        if (!linkable.contains(real) || is_side_target(library.target.name) || is_side_target(real) ||
            !seen.insert(library.target.name).second) {
            continue;
        }
        const bool scoped = library.target.name.contains("::");
        if (alias && scoped) {
            aliased.insert(real);
        }
        candidates.push_back({.target = library.target,
                              .fit = fit(library.target.name, names),
                              .scoped = scoped,
                              .shared = shared.contains(real)});
    }
    // An alias with `::` is how upstream wants its library to be linked, so the plain name isn't another choice.
    std::erase_if(candidates, [&](const Candidate& c) { return aliased.contains(c.target.name); });
    std::ranges::stable_sort(candidates, std::ranges::greater{}, &Candidate::score);
    if (candidates.size() == 1) {
        out.clear = candidates[0].fit > 0 || !scanner.unnamed();
    } else if (candidates.size() > 1) {
        const auto& best = candidates[0];
        const auto& next = candidates[1];
        constexpr int kVariant = 2;
        // `foo`, shared or not, next to `foo_static`: which one is static depends on upstream's options.
        out.clear = best.score() > next.score() && (best.fit >= kVariant || (best.fit == 1 && next.fit == 0)) &&
                    !(best.shared && next.fit >= kVariant);
    }
    for (auto& candidate : candidates) {
        out.targets.push_back(std::move(candidate.target));
    }
    return out;
}

std::vector<std::string> headers_in(const path& dir, bool recursive) {
    static constexpr std::array kExtensions{".h", ".hh", ".hpp", ".hxx"};
    std::vector<std::string> out;
    if (const auto files = fs::list_files(dir, recursive)) {
        for (const auto& file : *files) {
            if (std::ranges::contains(kExtensions, file.extension().string())) {
                if (const auto relative = fs::relative(file, dir)) {
                    out.push_back(relative->generic_string());
                }
            }
        }
    }
    return out;
}

std::optional<std::string> main_header(const std::vector<std::string>& files, std::string_view name) {
    std::set<std::string> names{plain(package_base_name(name))};
    const auto base = *names.begin();
    if (base.starts_with("lib") && base.size() > 3) {
        names.insert(base.substr(3)); // libpng -> png.h
    }
    if (const auto end = base.find_last_not_of("0123456789"); end != std::string::npos && end + 1 < base.size()) {
        names.insert(base.substr(0, end + 1)); // catch2 -> catch.hpp
    }
    std::vector<std::string> top;
    std::optional<std::string> nested;
    for (const auto& file : files) {
        const path p{file};
        const bool named = names.contains(plain(p.stem().string()));
        const auto depth = std::ranges::count(file, '/');
        if (named && depth == 0) {
            return file; // <zlib.h>
        }
        if (named && depth == 1 && !nested) {
            nested = file; // <spdlog/spdlog.h>
        }
        if (depth == 0) {
            top.push_back(file);
        }
    }
    if (nested) {
        return nested;
    }
    return top.size() == 1 ? std::optional{top.front()} : std::nullopt;
}

HeaderFacts find_header(const path& sources, std::string_view package) {
    HeaderFacts out;
    out.header = main_header(headers_in(sources / "include", true), package);
    if (!out.header) {
        out.header = main_header(headers_in(sources, false), package);
    }
    if (out.header) {
        return out;
    }
    const auto names = spellings(package_base_name(package));
    struct Candidate {
        std::string file;
        std::tuple<bool, bool, bool, std::ptrdiff_t> order;
    };
    std::vector<Candidate> found;
    for (const auto& file : headers_in(sources, true)) {
        const path p{file};
        if (std::ranges::any_of(p.parent_path(), [](const path& part) {
                return is_side_directory(part.string()) || part == "detail" || part == "internal" || part == "impl";
            })) {
            continue;
        }
        // Relative to where programs would look: below `include/`, or the sources' directory.
        auto shown = file;
        bool installed = false;
        constexpr std::string_view kInclude = "include/";
        if (const auto at = file.rfind(kInclude); at != std::string::npos && (at == 0 || file[at - 1] == '/')) {
            shown = file.substr(at + kInclude.size());
            installed = true;
        } else if (file.starts_with("src/") || file.starts_with("lib/")) {
            shown = file.substr(4);
        }
        const auto stem = plain(p.stem().string());
        found.push_back({.file = shown,
                         .order = {!names.contains(stem), stem != plain(p.parent_path().filename().string()),
                                   !installed, std::ranges::count(shown, '/')}});
    }
    std::ranges::sort(found, {}, [](const Candidate& c) { return std::tie(c.order, c.file); });
    for (auto& candidate : found) {
        if (out.candidates.size() < kMaxCandidates && !std::ranges::contains(out.candidates, candidate.file)) {
            out.candidates.push_back(std::move(candidate.file));
        }
    }
    return out;
}

std::optional<std::string> recognize_license(std::string_view text) {
    const auto words = license_words(text);
    // Conditions are numbered in some copies and have bullets in others.
    const auto is_number = [](std::string_view word) { return word == "1" || word == "2" || word == "3"; };
    auto unnumbered = words;
    std::erase_if(unnumbered, is_number);
    for (const auto& license : kLicenses) {
        std::vector<std::string_view> pattern;
        for (const auto word : license.words | std::views::split(' ')) {
            pattern.emplace_back(word.begin(), word.end());
        }
        std::erase_if(pattern, is_number);
        for (std::size_t at = 0; at <= kMaxTitle && at < unnumbered.size(); ++at) {
            if (unnumbered[at] == pattern.front() && matches(unnumbered, at, pattern)) {
                return std::string{license.id};
            }
        }
    }
    std::string joined;
    for (const auto& word : words) {
        joined += (joined.empty() ? "" : " ") + word;
    }
    for (const auto& license : kLongLicenses) {
        const auto begin = joined.find(license.begin);
        const auto end = joined.rfind(license.end);
        if (begin == std::string::npos || end == std::string::npos || end <= begin ||
            static_cast<std::size_t>(std::ranges::count(joined.substr(0, begin), ' ')) > kMaxTitle ||
            static_cast<std::size_t>(std::ranges::count(joined.substr(end), ' ')) > license.max_rest) {
            continue;
        }
        if (sha256_hex(joined.substr(begin, end - begin - 1)) == license.sha256) {
            return std::string{license.id};
        }
    }
    return std::nullopt;
}

std::optional<std::pair<std::string, std::string>> find_license(const path& sources) {
    constexpr std::size_t kMaxLicense = std::size_t{256} << 10U;
    std::optional<std::pair<std::string, std::string>> out;
    const auto files = fs::list_files(sources, false);
    if (!files) {
        return std::nullopt;
    }
    for (const auto& file : *files) {
        const auto name = file.filename().string();
        const auto text = lower(name);
        if (!text.starts_with("license") && !text.starts_with("licence") && !text.starts_with("copying")) {
            continue;
        }
        const auto content = fs::read_file(file);
        const auto id = content && content->size() <= kMaxLicense ? recognize_license(*content) : std::nullopt;
        if (!id || (out && out->second != *id)) {
            return std::nullopt; // a second license, or one cx doesn't know: a person has to read them
        }
        if (!out) {
            out = {name, *id};
        }
    }
    return out;
}

} // namespace cx::registry
