/**
 * @file check.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx check`: syntax-only compiles from `compile_commands.json`, with depfile stamps.
 */
#include "cx/buildsys/check.hpp"

#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace cx::check {
namespace {

using std::filesystem::path;

/// Just enough JSON for compile_commands.json: objects, arrays, strings, and
/// skipping numbers, booleans and null.
class Json {
public:
    explicit Json(std::string_view text) : text_(text) {}

    Result<std::vector<CompileCommand>> commands() {
        std::vector<CompileCommand> out;
        if (!expect('[')) {
            return error("expected `[`");
        }
        if (consume(']')) {
            return out;
        }
        do {
            auto command = object();
            if (!command) {
                return forward_error(command);
            }
            out.push_back(std::move(*command));
        } while (consume(','));
        if (!expect(']')) {
            return error("expected `,` or `]`");
        }
        return out;
    }

private:
    std::string_view text_;
    std::size_t pos_ = 0;

    void space() {
        while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_])) != 0) {
            ++pos_;
        }
    }
    bool consume(char c) {
        space();
        if (pos_ < text_.size() && text_[pos_] == c) {
            ++pos_;
            return true;
        }
        return false;
    }
    bool expect(char c) { return consume(c); }
    [[nodiscard]] Error error_value(std::string_view what) const {
        return Error{std::format("could not read compile_commands.json: {} at offset {}", what, pos_)};
    }
    template <typename T = std::vector<CompileCommand>>
    [[nodiscard]] Result<T> error(std::string_view what) const {
        return std::unexpected(error_value(what));
    }

    Result<std::string> string() {
        if (!consume('"')) {
            return error<std::string>("expected a string");
        }
        std::string out;
        while (pos_ < text_.size() && text_[pos_] != '"') {
            char c = text_[pos_++];
            if (c != '\\') {
                out += c;
                continue;
            }
            if (pos_ >= text_.size()) {
                break;
            }
            c = text_[pos_++];
            switch (c) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                unsigned code = 0;
                for (int i = 0; i < 4 && pos_ < text_.size(); ++i) {
                    code = code * 16 + static_cast<unsigned>(std::isdigit(static_cast<unsigned char>(text_[pos_]))
                                                                 ? text_[pos_] - '0'
                                                                 : (std::tolower(static_cast<unsigned char>(text_[pos_])) - 'a' + 10));
                    ++pos_;
                }
                // UTF-8 for the BMP; compile commands are almost always ASCII anyway.
                if (code < 0x80) {
                    out += static_cast<char>(code);
                } else if (code < 0x800) {
                    out += static_cast<char>(0xC0 | (code >> 6));
                    out += static_cast<char>(0x80 | (code & 0x3F));
                } else {
                    out += static_cast<char>(0xE0 | (code >> 12));
                    out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (code & 0x3F));
                }
                break;
            }
            default: out += c; // \" \\ \/
            }
        }
        if (!consume('"')) {
            return error<std::string>("unterminated string");
        }
        return out;
    }

    /// Skips a value of a key cx doesn't need.
    Result<void> skip() {
        space();
        if (pos_ >= text_.size()) {
            return error<void>("unexpected end");
        }
        const char c = text_[pos_];
        if (c == '"') {
            return string().transform([](const std::string&) {});
        }
        if (c == '[' || c == '{') {
            const char close = c == '[' ? ']' : '}';
            ++pos_;
            if (consume(close)) {
                return {};
            }
            do {
                if (close == '}') {
                    if (auto key = string(); !key || !consume(':')) {
                        return error<void>("expected a key");
                    }
                }
                if (auto v = skip(); !v) {
                    return v;
                }
            } while (consume(','));
            return consume(close) ? Result<void>{} : error<void>("unterminated value");
        }
        while (pos_ < text_.size() && text_[pos_] != ',' && text_[pos_] != '}' && text_[pos_] != ']') {
            ++pos_;
        }
        return {};
    }

    Result<CompileCommand> object() {
        CompileCommand out;
        std::optional<std::string> command;
        if (!consume('{')) {
            return error<CompileCommand>("expected `{`");
        }
        if (!consume('}')) {
            do {
                auto key = string();
                if (!key || !consume(':')) {
                    return error<CompileCommand>("expected a key");
                }
                if (*key == "directory" || *key == "file" || *key == "command") {
                    auto value = string();
                    if (!value) {
                        return forward_error(value);
                    }
                    if (*key == "directory") {
                        out.directory = *value;
                    } else if (*key == "file") {
                        out.file = *value;
                    } else {
                        command = std::move(*value);
                    }
                } else if (*key == "arguments") {
                    if (!consume('[')) {
                        return error<CompileCommand>("`arguments` must be an array");
                    }
                    if (!consume(']')) {
                        do {
                            auto arg = string();
                            if (!arg) {
                                return forward_error(arg);
                            }
                            out.arguments.push_back(std::move(*arg));
                        } while (consume(','));
                        if (!consume(']')) {
                            return error<CompileCommand>("unterminated `arguments`");
                        }
                    }
                } else if (auto skipped = skip(); !skipped) {
                    return forward_error(skipped);
                }
            } while (consume(','));
            if (!consume('}')) {
                return error<CompileCommand>("expected `,` or `}`");
            }
        }
        if (out.arguments.empty() && command) {
#ifdef _WIN32
            out.arguments = split_command(*command, true);
#else
            out.arguments = split_command(*command, false);
#endif
        }
        if (out.file.is_relative()) {
            out.file = (out.directory / out.file).lexically_normal();
        }
        return out;
    }
};

std::string lower(std::string_view s) {
    std::string out;
    for (char c : s) {
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

/// nullopt when the file is missing. (Not a sentinel value: file_clock's epoch may be
/// in the future, as with libstdc++, so current times can be negative.)
std::optional<std::filesystem::file_time_type> mtime(const path& p) {
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(p, ec);
    return ec ? std::nullopt : std::optional{t};
}

struct Job {
    const CompileCommand* command;
    std::vector<std::string> arguments;
    path stamp;
    path depfile;
};

/// Whether a stamp is newer than everything its depfile lists (and the depfile exists).
bool fresh(const Job& job, bool msvc) {
    const auto stamp_time = mtime(job.stamp);
    if (!stamp_time || msvc) {
        return false;
    }
    auto deps = fs::read_file(job.depfile);
    if (!deps) {
        return false;
    }
    const auto files = parse_depfile(*deps);
    if (files.empty()) {
        return false;
    }
    return std::ranges::all_of(files, [&](const std::string& f) {
        const path p = path{f}.is_absolute() ? path{f} : job.command->directory / f;
        const auto t = mtime(p);
        return t && *t <= *stamp_time;
    });
}

} // namespace

Result<std::vector<CompileCommand>> parse_compile_commands(std::string_view json) { return Json{json}.commands(); }

std::vector<std::string> split_command(std::string_view command, bool windows) {
    std::vector<std::string> out;
    std::string current;
    bool in_word = false;
    for (std::size_t i = 0; i < command.size(); ++i) {
        const char c = command[i];
        if (c == ' ' || c == '\t' || c == '\n') {
            if (in_word) {
                out.push_back(std::move(current));
                current.clear();
                in_word = false;
            }
            continue;
        }
        in_word = true;
        if (windows) {
            // CommandLineToArgvW: backslashes are literal unless they precede a quote.
            if (c == '\\') {
                std::size_t n = 0;
                while (i < command.size() && command[i] == '\\') {
                    ++n;
                    ++i;
                }
                if (i < command.size() && command[i] == '"') {
                    current.append(n / 2, '\\');
                    if (n % 2 == 1) {
                        current += '"';
                        continue;
                    }
                    --i; // the quote is handled below
                    continue;
                }
                current.append(n, '\\');
                --i;
                continue;
            }
            if (c == '"') {
                // Toggle quoting until the next unescaped quote.
                for (++i; i < command.size() && command[i] != '"'; ++i) {
                    if (command[i] == '\\' && i + 1 < command.size() && command[i + 1] == '"') {
                        current += '"';
                        ++i;
                    } else {
                        current += command[i];
                    }
                }
                continue;
            }
            current += c;
            continue;
        }
        if (c == '\\' && i + 1 < command.size()) {
            current += command[++i];
        } else if (c == '\'') {
            for (++i; i < command.size() && command[i] != '\''; ++i) {
                current += command[i];
            }
        } else if (c == '"') {
            for (++i; i < command.size() && command[i] != '"'; ++i) {
                if (command[i] == '\\' && i + 1 < command.size() &&
                    (command[i + 1] == '"' || command[i + 1] == '\\' || command[i + 1] == '$' ||
                     command[i + 1] == '`')) {
                    ++i;
                }
                current += command[i];
            }
        } else {
            current += c;
        }
    }
    if (in_word) {
        out.push_back(std::move(current));
    }
    return out;
}

bool is_msvc(std::string_view compiler) {
    const auto name = lower(path{std::string{compiler}}.filename().string());
    return name == "cl" || name == "cl.exe" || name == "clang-cl" || name == "clang-cl.exe";
}

bool is_nvcc(std::string_view compiler) {
    const auto name = lower(path{std::string{compiler}}.filename().string());
    return name == "nvcc" || name == "nvcc.exe";
}

std::vector<std::string> without_outputs(const std::vector<std::string>& arguments) {
    if (arguments.empty()) {
        return arguments;
    }
    const bool msvc = is_msvc(arguments.front());
    std::vector<std::string> out{arguments.front()};
    for (std::size_t i = 1; i < arguments.size(); ++i) {
        const auto& a = arguments[i];
        if (msvc) {
            // A precompiled header may not be built yet: /FI includes the header itself.
            if (a.starts_with("/Fo") || a.starts_with("-Fo") || a.starts_with("/Fd") || a.starts_with("-Fd") ||
                a.starts_with("/Yu") || a.starts_with("-Yu") || a.starts_with("/Fp") || a.starts_with("-Fp")) {
                continue;
            }
            out.push_back(a);
            continue;
        }
        // Clang's precompiled header may not be built yet; the `-include` of the
        // header that follows it works without it (GCC's `-include` falls back by itself).
        if (a == "-Xclang" && i + 3 < arguments.size() && arguments[i + 1] == "-include-pch" &&
            arguments[i + 2] == "-Xclang") {
            i += 3;
            continue;
        }
        if (a == "-o" || a == "-MF" || a == "-MT" || a == "-MQ") {
            ++i; // and its value
            continue;
        }
        if (a == "-MD" || a == "-MMD" || (a.starts_with("-o") && a.size() > 2) || a.starts_with("-MF") ||
            a.starts_with("-MT") || a.starts_with("-fdeps-")) { // GCC's module dependencies, an error without -MD
            continue;
        }
        out.push_back(a);
    }
    return out;
}

std::vector<std::string> syntax_only(std::vector<std::string> arguments, const path& depfile) {
    if (arguments.empty()) {
        return arguments;
    }
    auto out = without_outputs(arguments);
    if (is_msvc(arguments.front())) {
        out.insert(out.begin() + 1, "/Zs");
    } else if (is_nvcc(arguments.front())) {
        // nvcc can't stop after parsing: the object goes where it is thrown away.
        out.insert(out.begin() + 1, {"-MD", "-MF", depfile.string(), "-o", depfile.string() + ".o"});
    } else {
        std::erase(out, "-c"); // `-fsyntax-only` replaces it, and Clang warns that it is unused
        out.insert(out.begin() + 1, {"-fsyntax-only", "-MD", "-MF", depfile.string()});
    }
    return out;
}

std::vector<std::string> module_map_targets(const std::vector<CompileCommand>& commands, const std::set<path>& files) {
    std::set<std::string> targets;
    for (const auto& command : commands) {
        if (!files.contains(command.file.lexically_normal())) {
            continue;
        }
        for (const auto& argument : command.arguments) {
            // Clang and MSVC read it as a response file, GCC as its module mapper.
            std::string_view map = argument;
            if (map.starts_with('@')) {
                map.remove_prefix(1);
            } else if (constexpr std::string_view kMapper = "-fmodule-mapper="; map.starts_with(kMapper)) {
                map.remove_prefix(kMapper.size());
                // cx's own mapper program: `|<cx> __gcc-mapper <map> [<name>=<bmi>]...`.
                if (constexpr std::string_view kProgram = " __gcc-mapper "; map.starts_with('|')) {
                    const auto at = map.find(kProgram);
                    map = at == std::string_view::npos ? std::string_view{} : map.substr(at + kProgram.size());
                    map = map.substr(0, map.find(' '));
                }
            } else {
                continue;
            }
            if (const auto dir = map.find(".dir/"); map.ends_with(".modmap") && dir != std::string_view::npos) {
                targets.insert(std::string{map.substr(0, dir)} + ".dir/CXX.dd");
            }
        }
    }
    return {targets.begin(), targets.end()};
}

std::vector<std::string> parse_depfile(std::string_view text) {
    std::vector<std::string> out;
    // The rule's target ends at the first ':' followed by whitespace, which a Windows
    // drive letter ("C:/...") never is.
    const auto colon = [&] {
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == ':' && (i + 1 == text.size() || text[i + 1] == ' ' || text[i + 1] == '\t' ||
                                   text[i + 1] == '\n' || text[i + 1] == '\r')) {
                return i;
            }
        }
        return std::string_view::npos;
    }();
    if (colon == std::string_view::npos) {
        return out;
    }
    std::string current;
    for (std::size_t i = colon + 1; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\\' && i + 1 < text.size() && (text[i + 1] == '\n' || text[i + 1] == '\r')) {
            ++i; // a line continuation
            continue;
        }
        if (c == '\\' && i + 1 < text.size() && (text[i + 1] == ' ' || text[i + 1] == '#')) {
            current += text[++i];
            continue;
        }
        if (c == '$' && i + 1 < text.size() && text[i + 1] == '$') {
            current += text[++i];
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (!current.empty()) {
                out.push_back(std::move(current));
                current.clear();
            }
            if (c == '\n' && i + 1 < text.size() && text[i + 1] != ' ' && text[i + 1] != '\t') {
                break; // the next rule (e.g. phony targets for headers)
            }
            continue;
        }
        current += c;
    }
    if (!current.empty()) {
        out.push_back(std::move(current));
    }
    return out;
}

Result<Summary> run(const Options& options) {
    const auto file = options.build_dir / "compile_commands.json";
    auto text = fs::read_file(file);
    if (!text) {
        return fail("`{}` is missing; the build tree has no compile commands (a multi-config generator like "
                    "Visual Studio doesn't write them; use Ninja)",
                    file.string());
    }
    auto commands = parse_compile_commands(*text);
    if (!commands) {
        return forward_error(commands);
    }
    std::vector<Job> jobs;
    std::set<path> seen;
    for (const auto& command : *commands) {
        const auto source = command.file.lexically_normal();
        if (!options.files.contains(source) || command.arguments.empty() || !seen.insert(source).second) {
            continue;
        }
        const auto key = fs::hex(fs::fnv1a(source.generic_string() + "\n" + command.directory.generic_string()));
        Job job{.command = &command,
                .arguments = {},
                .stamp = options.stamp_dir / (key + ".ok"),
                .depfile = options.stamp_dir / (key + ".d")};
        job.arguments = syntax_only(command.arguments, job.depfile);
        jobs.push_back(std::move(job));
    }
    if (auto made = fs::create_directories(options.stamp_dir); !made) {
        return forward_error(made);
    }

    Summary summary;
    summary.checked = jobs.size();
    std::mutex lock; // around on_output and summary
    std::optional<Error> failure;
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
        for (std::size_t i = next++; i < jobs.size(); i = next++) {
            const auto& job = jobs[i];
            const bool msvc = is_msvc(job.arguments.front());
            std::string joined;
            for (const auto& a : job.arguments) {
                joined += a + '\n';
            }
            // The stamp holds the command and the output of the check that wrote it.
            if (fresh(job, msvc)) {
                if (auto stored = fs::read_file(job.stamp); stored && stored->starts_with(joined)) {
                    std::scoped_lock guard{lock};
                    ++summary.fresh;
                    if (options.on_output && stored->size() > joined.size() + 1) {
                        options.on_output(std::string_view{*stored}.substr(joined.size() + 1));
                    }
                    continue;
                }
            }
            std::string output;
            auto ran = process::run(job.arguments, {.cwd = job.command->directory,
                                                    .on_output = [&](std::string_view chunk) { output += chunk; }});
            std::scoped_lock guard{lock};
            if (!ran) {
                failure = ran.error();
                continue;
            }
            if (options.on_output && !output.empty()) {
                options.on_output(output);
            }
            if (ran->ok()) {
                (void)fs::write_file(job.stamp, joined + "\n" + output);
            } else {
                (void)fs::remove_file(job.stamp);
                ++summary.failed;
            }
        }
    };
    const unsigned workers = std::max(1U, std::min<unsigned>(options.jobs, static_cast<unsigned>(jobs.size())));
    // std::thread, not std::jthread: Apple's libc++ only has jthread behind -fexperimental-library.
    std::vector<std::thread> threads;
    for (unsigned i = 1; i < workers; ++i) {
        threads.emplace_back(work);
    }
    work();
    for (auto& thread : threads) {
        thread.join();
    }
    if (failure) {
        return std::unexpected(*failure);
    }
    return summary;
}

} // namespace cx::check
