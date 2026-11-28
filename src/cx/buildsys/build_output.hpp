#pragma once

// What cx does with the output of `cmake --build` (roadmap 14):
//
//  - On a terminal (and without --verbose), progress lines from Ninja ("[3/97] ...")
//    and Make ("[ 42%] ...") become one updating progress bar, build-system chatter
//    is dropped, and everything else (compiler diagnostics) is shown as it arrives.
//    Warnings are counted per package and summarized at the end.
//  - With --message-format json, diagnostics are also reported as
//    "compiler-message" lines on stdout.
//  - Otherwise the output is passed through unchanged.

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx {

struct Progress {
    std::optional<int> done;    // Ninja: finished edges
    std::optional<int> total;   // Ninja: all edges
    std::optional<int> percent; // Make
    std::string what;           // the file being built, e.g. "parser.cpp"
};

/// Parses a Ninja or Make progress line (without ANSI escapes).
std::optional<Progress> parse_progress(std::string_view line);

struct Diagnostic {
    std::string file;
    int line = 0;
    int column = 0;    // 0 when unknown (MSVC may omit it)
    std::string level; // "warning", "error", "fatal error", "note"
    std::string message;
};

/// Parses a GCC/Clang ("file:1:2: warning: ...") or MSVC ("file(1,2): warning C4100: ...")
/// diagnostic line (without ANSI escapes).
std::optional<Diagnostic> parse_diagnostic(std::string_view line);

/// Removes ANSI escape sequences.
std::string strip_ansi(std::string_view text);

/// Build-system lines that carry no information for users ("Built target ...").
bool is_chatter(std::string_view line);

class BuildOutput {
  public:
    /// `packages` maps package roots to names, to attribute diagnostics.
    BuildOutput(bool progress_bar, bool json, std::vector<std::pair<std::filesystem::path, std::string>> packages);

    /// Feeds raw output; complete lines are handled immediately.
    void feed(std::string_view chunk);
    /// Flushes a partial last line, clears the progress bar and prints the summary.
    void finish(bool success);

  private:
    void handle(std::string_view raw);
    void print(std::string_view raw);
    void draw();
    void clear();
    [[nodiscard]] std::string package_of(const std::string &file) const;

    bool progress_bar_;
    bool json_;
    std::vector<std::pair<std::filesystem::path, std::string>> packages_;
    std::string pending_;
    Progress last_;
    bool bar_visible_ = false;
    std::map<std::string, int> warnings_; // package -> count
};

} // namespace cx
