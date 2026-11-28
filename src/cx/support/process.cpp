// The platform-independent parts of process.hpp. Starting processes is in
// process_posix.cpp and process_win.cpp.

#include "cx/support/process.hpp"

#include <cstddef>

namespace cx::process {

std::string to_display(const std::vector<std::string>& argv) {
    std::string out;
    for (const auto& arg : argv) {
        if (!out.empty()) {
            out += ' ';
        }
        if (arg.empty() || arg.find_first_of(" \t\"'$\\") != std::string::npos) {
            out += '\'';
            for (char c : arg) {
                if (c == '\'') {
                    out += "'\\''";
                } else {
                    out += c;
                }
            }
            out += '\'';
        } else {
            out += arg;
        }
    }
    return out;
}

std::string windows_quote(std::string_view arg) {
    // An argument without blanks or quotes needs no quoting (but an empty one does).
    if (!arg.empty() && arg.find_first_of(" \t\n\v\"") == std::string_view::npos) {
        return std::string{arg};
    }
    // The rules of CommandLineToArgvW: backslashes are literal unless they precede a
    // quote, where 2n backslashes give n, and 2n+1 give n plus a literal quote.
    std::string out = "\"";
    std::size_t backslashes = 0;
    for (char c : arg) {
        if (c == '\\') {
            ++backslashes;
            continue;
        }
        if (c == '"') {
            out.append(2 * backslashes + 1, '\\');
        } else {
            out.append(backslashes, '\\');
        }
        backslashes = 0;
        out += c;
    }
    // Before the closing quote, every backslash must be doubled.
    out.append(2 * backslashes, '\\');
    out += '"';
    return out;
}

std::string windows_command_line(const std::vector<std::string>& argv) {
    std::string out;
    for (const auto& arg : argv) {
        if (!out.empty()) {
            out += ' ';
        }
        out += windows_quote(arg);
    }
    return out;
}

Result<Output> run_checked(const std::vector<std::string>& argv, const Options& options) {
    return run(argv, options).and_then([&](Output output) -> Result<Output> {
        if (!output.ok()) {
            return fail("command `{}` failed with exit code {}", to_display(argv), output.exit_code);
        }
        return output;
    });
}

} // namespace cx::process
