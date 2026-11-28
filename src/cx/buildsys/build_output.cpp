#include "cx/buildsys/build_output.hpp"

#include "cx/cli/messages.hpp"
#include "cx/support/term.hpp"

#include <charconv>
#include <cstdio>
#include <filesystem>
#include <print>

namespace cx {
namespace {

std::optional<int> number(std::string_view text) {
    while (!text.empty() && text.front() == ' ') {
        text.remove_prefix(1);
    }
    int value = 0;
    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

/// "Building CXX object CMakeFiles/x.dir/src/parser.cpp.o" -> "parser.cpp".
std::string what_of(std::string_view description) {
    auto last = description.substr(description.find_last_of(' ') + 1);
    if (const auto slash = last.find_last_of("/\\"); slash != std::string_view::npos) {
        last.remove_prefix(slash + 1);
    }
    for (std::string_view ext : {".o", ".obj"}) {
        if (last.ends_with(ext)) {
            last.remove_suffix(ext.size());
        }
    }
    return std::string{last};
}

} // namespace

std::string strip_ansi(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\x1b' && i + 1 < text.size() && text[i + 1] == '[') {
            i += 2;
            while (i < text.size() && !(text[i] >= '@' && text[i] <= '~')) {
                ++i;
            }
            continue;
        }
        out += text[i];
    }
    return out;
}

std::optional<Progress> parse_progress(std::string_view line) {
    if (!line.starts_with('[')) {
        return std::nullopt;
    }
    const auto close = line.find(']');
    if (close == std::string_view::npos) {
        return std::nullopt;
    }
    const auto inside = line.substr(1, close - 1);
    auto rest = line.substr(close + 1);
    while (!rest.empty() && rest.front() == ' ') {
        rest.remove_prefix(1);
    }
    Progress p;
    p.what = what_of(rest);
    if (const auto slash = inside.find('/'); slash != std::string_view::npos) {
        p.done = number(inside.substr(0, slash));
        p.total = number(inside.substr(slash + 1));
        if (!p.done || !p.total) {
            return std::nullopt;
        }
        return p;
    }
    if (inside.ends_with('%')) {
        p.percent = number(inside.substr(0, inside.size() - 1));
        if (!p.percent) {
            return std::nullopt;
        }
        return p;
    }
    return std::nullopt;
}

std::optional<Diagnostic> parse_diagnostic(std::string_view line) {
    constexpr std::string_view kLevels[] = {"fatal error", "error", "warning", "note"};
    // GCC and Clang: <file>:<line>:<column>: <level>: <message>
    for (const auto level : kLevels) {
        const auto marker = std::string{": "} + std::string{level} + ": ";
        const auto at = line.find(marker);
        if (at == std::string_view::npos) {
            continue;
        }
        const auto location = line.substr(0, at);
        // Split from the right: the file itself may contain ':' (C:/...).
        const auto c2 = location.rfind(':');
        if (c2 == std::string_view::npos) {
            continue;
        }
        const auto c1 = location.rfind(':', c2 - 1);
        if (c1 == std::string_view::npos || c1 == 0) {
            continue;
        }
        const auto ln = number(location.substr(c1 + 1, c2 - c1 - 1));
        const auto col = number(location.substr(c2 + 1));
        if (!ln || !col) {
            continue;
        }
        return Diagnostic{.file = std::string{location.substr(0, c1)},
                          .line = *ln,
                          .column = *col,
                          .level = std::string{level},
                          .message = std::string{line.substr(at + marker.size())}};
    }
    // MSVC: <file>(<line>[,<column>]): <level> <code>: <message>
    for (const auto level : kLevels) {
        const auto marker = std::string{"): "} + std::string{level} + " ";
        const auto at = line.find(marker);
        if (at == std::string_view::npos) {
            continue;
        }
        const auto open = line.rfind('(', at);
        if (open == std::string_view::npos || open == 0) {
            continue;
        }
        auto inside = line.substr(open + 1, at - open - 1);
        std::optional<int> col = 0;
        if (const auto comma = inside.find(','); comma != std::string_view::npos) {
            col = number(inside.substr(comma + 1));
            inside = inside.substr(0, comma);
        }
        const auto ln = number(inside);
        const auto rest = line.substr(at + marker.size());
        const auto colon = rest.find(": ");
        if (!ln || !col || colon == std::string_view::npos) {
            continue;
        }
        return Diagnostic{.file = std::string{line.substr(0, open)},
                          .line = *ln,
                          .column = *col,
                          .level = std::string{level},
                          .message = std::string{rest.substr(colon + 2)}};
    }
    return std::nullopt;
}

bool is_chatter(std::string_view line) {
    for (std::string_view prefix : {"Scanning dependencies of target", "Consolidate compiler generated dependencies",
                                    "ninja: no work to do", "ninja: Entering directory"}) {
        if (line.starts_with(prefix)) {
            return true;
        }
    }
    // make[2]: Entering directory '...' / gmake[1]: Leaving directory '...'
    return (line.starts_with("make") || line.starts_with("gmake")) &&
           (line.find("Entering directory") != std::string_view::npos ||
            line.find("Leaving directory") != std::string_view::npos ||
            line.find("Nothing to be done") != std::string_view::npos);
}

BuildOutput::BuildOutput(bool progress_bar, bool json,
                         std::vector<std::pair<std::filesystem::path, std::string>> packages)
    : progress_bar_(progress_bar), json_(json), packages_(std::move(packages)) {}

void BuildOutput::feed(std::string_view chunk) {
    pending_ += chunk;
    std::size_t start = 0;
    for (std::size_t nl = pending_.find('\n'); nl != std::string::npos; nl = pending_.find('\n', start)) {
        handle(std::string_view{pending_}.substr(start, nl - start));
        start = nl + 1;
    }
    pending_.erase(0, start);
}

void BuildOutput::finish(bool success) {
    if (!pending_.empty()) {
        handle(pending_);
        pending_.clear();
    }
    clear();
    if (json_ || !success) {
        return;
    }
    for (const auto &[package, count] : warnings_) {
        term::warn(std::format("`{}` generated {} warning{}", package, count, count == 1 ? "" : "s"));
    }
}

void BuildOutput::handle(std::string_view raw) {
    if (raw.ends_with('\r')) {
        raw.remove_suffix(1);
    }
    const auto line = strip_ansi(raw);
    if (auto progress = parse_progress(line)) {
        // "[100%] Built target x" is progress without a file; keep the last file shown.
        if (line.find("Built target") == std::string::npos) {
            last_ = std::move(*progress);
        } else {
            last_.percent = progress->percent;
        }
        if (progress_bar_) {
            draw();
        } else if (!json_) {
            print(raw); // passthrough mode keeps the build tool's own lines
        }
        return;
    }
    if (progress_bar_ && is_chatter(line)) {
        return;
    }
    if (auto diagnostic = parse_diagnostic(line)) {
        const auto package = package_of(diagnostic->file);
        if (diagnostic->level == "warning") {
            ++warnings_[package.empty() ? std::string{"build"} : package];
        }
        if (json_) {
            auto msg = messages::message("compiler-message");
            msg.set("package", package.empty() ? json::Value{} : json::Value{package});
            msg.set("level", diagnostic->level);
            // With `/` like every other path cx reports: MSVC writes `C:\...`.
            msg.set("file", std::filesystem::path{diagnostic->file}.generic_string());
            msg.set("line", diagnostic->line);
            msg.set("column", diagnostic->column);
            msg.set("message", diagnostic->message);
            messages::emit(msg);
        }
    }
    print(raw);
}

void BuildOutput::print(std::string_view raw) {
    clear();
    std::println(stderr, "{}", raw);
    if (progress_bar_) {
        draw();
    }
}

void BuildOutput::draw() {
    constexpr int kWidth = 25;
    int filled = 0;
    std::string count;
    if (last_.done && last_.total && *last_.total > 0) {
        filled = *last_.done * kWidth / *last_.total;
        count = std::format("{}/{}", *last_.done, *last_.total);
    } else if (last_.percent) {
        filled = *last_.percent * kWidth / 100;
        count = std::format("{}%", *last_.percent);
    } else {
        return;
    }
    std::string bar(static_cast<std::size_t>(kWidth), ' ');
    for (int i = 0; i < filled && i < kWidth; ++i) {
        bar[static_cast<std::size_t>(i)] = '=';
    }
    if (filled < kWidth) {
        bar[static_cast<std::size_t>(filled)] = '>';
    }
    // Padded like a status line: "    Building [====>    ] 42/97: parser.cpp".
    const auto verb = term::paint_padded("Building", 0, term::Style::Header, term::Stream::Err);
    std::print(stderr, "\r\x1b[2K    {} [{}] {}{}", verb, bar, count, last_.what.empty() ? "" : ": " + last_.what);
    std::fflush(stderr);
    bar_visible_ = true;
}

void BuildOutput::clear() {
    if (bar_visible_) {
        std::print(stderr, "\r\x1b[2K");
        std::fflush(stderr);
        bar_visible_ = false;
    }
}

std::string BuildOutput::package_of(const std::string &file) const {
    const std::filesystem::path p{file};
    std::string best;
    std::size_t best_len = 0;
    for (const auto &[root, name] : packages_) {
        const auto root_text = root.generic_string();
        const auto file_text = p.generic_string();
        if (file_text.starts_with(root_text + "/") && root_text.size() > best_len) {
            best = name;
            best_len = root_text.size();
        }
    }
    return best;
}

} // namespace cx
