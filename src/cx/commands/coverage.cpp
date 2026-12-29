/**
 * @file coverage.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading coverage data from Clang and GCC, and writing the reports.
 */
#include "cx/commands/coverage.hpp"

#include "cx/buildsys/provision.hpp"
#include "cx/formats/json.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/process.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace cx::coverage {
namespace {

using std::filesystem::path;

template <typename T>
std::optional<T> number(std::string_view text) {
    T value{};
    const auto* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (text.empty() || ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return value;
}

/// Splits "a,b,c" into at most `parts` fields (the last one keeps its commas).
std::vector<std::string_view> fields(std::string_view text, std::size_t parts) {
    std::vector<std::string_view> out;
    while (out.size() + 1 < parts) {
        const auto comma = text.find(',');
        if (comma == std::string_view::npos) {
            break;
        }
        out.push_back(text.substr(0, comma));
        text.remove_prefix(comma + 1);
    }
    out.push_back(text);
    return out;
}

void add_function(File& file, const std::string& name, unsigned line, std::uint64_t count) {
    auto [it, inserted] = file.functions.try_emplace(name, Function{.line = line, .count = count});
    if (!inserted) {
        it->second.count += count;
        if (line != 0 && (it->second.line == 0 || line < it->second.line)) {
            it->second.line = line;
        }
    }
}

void add_branch(File& file, std::tuple<unsigned, unsigned, unsigned> key, std::optional<std::uint64_t> taken) {
    auto [it, inserted] = file.branches.try_emplace(key, taken);
    if (!inserted && taken) {
        it->second = it->second.value_or(0) + *taken;
    }
}

std::string xml_escape(std::string_view text) {
    std::string out;
    for (const char c : text) {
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

/// A rate as Cobertura writes it: 0 to 1, four decimals.
std::string rate(const Counts& c) {
    return std::format("{:.4f}", c.total == 0 ? 1.0 : static_cast<double>(c.covered) / static_cast<double>(c.total));
}

/// The path shown for a file: relative to `root` when it's inside, else absolute.
std::string display(const std::string& file, const path& root) {
    const auto relative = path{file}.lexically_relative(root);
    if (relative.empty() || *relative.begin() == "..") {
        return path{file}.generic_string();
    }
    return relative.generic_string();
}

std::string counts_text(const Counts& c) {
    return c.total == 0 ? std::string{"-"} : std::format("{} ({}/{})", c.percent(), c.covered, c.total);
}

constexpr std::string_view kStyle = R"css(body { font-family: system-ui, sans-serif; margin: 2em; color: #222; }
table { border-collapse: collapse; }
th, td { padding: 0.2em 0.8em; text-align: left; }
th { border-bottom: 1px solid #888; }
td.num { text-align: right; font-variant-numeric: tabular-nums; }
table.source td { padding: 0 0.6em; font-family: ui-monospace, monospace; white-space: pre; }
tr.hit td.count { background: #d7f5d7; }
tr.miss td.count, tr.miss td.code { background: #fbd9d9; }
td.line { color: #888; text-align: right; }
@media (prefers-color-scheme: dark) {
  body { background: #1b1b1b; color: #ddd; }
  tr.hit td.count { background: #1f4d1f; }
  tr.miss td.count, tr.miss td.code { background: #5a2323; }
}
)css";

std::string page(std::string_view title, std::string_view body) {
    return std::format("<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n<title>{}</title>\n"
                       "<style>\n{}</style>\n</head>\n<body>\n{}</body>\n</html>\n",
                       xml_escape(title), kStyle, body);
}

} // namespace

void Report::merge(const Report& other) {
    for (const auto& [name, theirs] : other.files) {
        auto& mine = files[name];
        for (const auto& [line, count] : theirs.lines) {
            mine.lines[line] += count;
        }
        for (const auto& [fn, f] : theirs.functions) {
            add_function(mine, fn, f.line, f.count);
        }
        for (const auto& [key, taken] : theirs.branches) {
            add_branch(mine, key, taken);
        }
    }
}

std::string Counts::percent() const {
    if (total == 0) {
        return "-";
    }
    return std::format("{:.1f}%", 100.0 * static_cast<double>(covered) / static_cast<double>(total));
}

Totals totals(const File& file) {
    Totals t;
    t.lines.total = file.lines.size();
    t.lines.covered =
        static_cast<std::size_t>(std::ranges::count_if(file.lines, [](const auto& l) { return l.second > 0; }));
    t.functions.total = file.functions.size();
    t.functions.covered = static_cast<std::size_t>(
        std::ranges::count_if(file.functions, [](const auto& f) { return f.second.count > 0; }));
    t.branches.total = file.branches.size();
    t.branches.covered = static_cast<std::size_t>(
        std::ranges::count_if(file.branches, [](const auto& b) { return b.second.value_or(0) > 0; }));
    return t;
}

Totals totals(const Report& report) {
    Totals sum;
    for (const auto& [name, file] : report.files) {
        const auto t = totals(file);
        for (auto [into, from] : {std::pair{&sum.lines, &t.lines}, std::pair{&sum.functions, &t.functions},
                                  std::pair{&sum.branches, &t.branches}}) {
            into->covered += from->covered;
            into->total += from->total;
        }
    }
    return sum;
}

Result<Report> parse_lcov(std::string_view text) {
    Report report;
    File* current = nullptr;
    std::size_t line_number = 0;
    while (!text.empty()) {
        ++line_number;
        const auto newline = text.find('\n');
        auto line = text.substr(0, newline);
        text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        const auto bad = [&]() -> Result<Report> {
            return fail("line {} of the lcov data is not valid: `{}`", line_number, line);
        };
        if (line.starts_with("SF:")) {
            current = &report.files[path{std::string{line.substr(3)}}.lexically_normal().generic_string()];
            continue;
        }
        if (line == "end_of_record") {
            current = nullptr;
            continue;
        }
        if (current == nullptr) {
            continue; // TN:, VER: and anything else outside a record
        }
        if (line.starts_with("DA:")) {
            const auto f = fields(line.substr(3), 3);
            const auto at = f.size() >= 2 ? number<unsigned>(f[0]) : std::nullopt;
            const auto count = f.size() >= 2 ? number<std::uint64_t>(f[1]) : std::nullopt;
            if (!at || !count) {
                return bad();
            }
            current->lines[*at] += *count;
        } else if (line.starts_with("FN:")) {
            // FN:<line>,<name> or FN:<line>,<end line>,<name>
            auto f = fields(line.substr(3), 2);
            const auto at = f.size() == 2 ? number<unsigned>(f[0]) : std::nullopt;
            if (!at) {
                return bad();
            }
            auto name = f[1];
            if (const auto comma = name.find(',');
                comma != std::string_view::npos && number<unsigned>(name.substr(0, comma))) {
                name.remove_prefix(comma + 1);
            }
            add_function(*current, std::string{name}, *at, 0);
        } else if (line.starts_with("FNDA:")) {
            const auto f = fields(line.substr(5), 2);
            const auto count = f.size() == 2 ? number<std::uint64_t>(f[0]) : std::nullopt;
            if (!count) {
                return bad();
            }
            add_function(*current, std::string{f[1]}, 0, *count);
        } else if (line.starts_with("BRDA:")) {
            const auto f = fields(line.substr(5), 4);
            if (f.size() != 4) {
                return bad();
            }
            const auto at = number<unsigned>(f[0]);
            const auto block = number<unsigned>(f[1]);
            const auto branch = number<unsigned>(f[2]);
            const auto taken = f[3] == "-" ? std::optional<std::uint64_t>{} : number<std::uint64_t>(f[3]);
            if (!at || !block || !branch || (f[3] != "-" && !taken)) {
                return bad();
            }
            add_branch(*current, {*at, *block, *branch}, taken);
        }
    }
    return report;
}

Result<Report> parse_gcov_json(std::string_view text) {
    Report report;
    while (!text.empty()) {
        const auto newline = text.find('\n');
        const auto document = text.substr(0, newline);
        text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
        if (document.find_first_not_of(" \t\r") == std::string_view::npos) {
            continue;
        }
        auto parsed = json::parse(document);
        if (!parsed) {
            return fail("gcov printed something that is not JSON: {}", parsed.error().message());
        }
        path cwd;
        if (const auto* dir = parsed->find("current_working_directory"); dir != nullptr && dir->as_string()) {
            cwd = *dir->as_string();
        }
        const auto* files = parsed->find("files");
        if (files == nullptr || files->as_array() == nullptr) {
            continue;
        }
        for (const auto& entry : *files->as_array()) {
            const auto* name = entry.find("file");
            if (name == nullptr || name->as_string() == nullptr) {
                continue;
            }
            path file{*name->as_string()};
            if (file.is_relative()) {
                file = cwd / file;
            }
            auto& out = report.files[file.lexically_normal().generic_string()];
            if (const auto* functions = entry.find("functions"); functions != nullptr && functions->as_array()) {
                for (const auto& fn : *functions->as_array()) {
                    const auto* demangled = fn.find("demangled_name");
                    const auto* mangled = fn.find("name");
                    const auto* fn_name = demangled != nullptr && demangled->as_string() ? demangled : mangled;
                    if (fn_name == nullptr || fn_name->as_string() == nullptr) {
                        continue;
                    }
                    const auto* start = fn.find("start_line");
                    const auto* count = fn.find("execution_count");
                    add_function(out, *fn_name->as_string(),
                                 static_cast<unsigned>(start != nullptr ? start->as_integer().value_or(0) : 0),
                                 static_cast<std::uint64_t>(count != nullptr ? count->as_integer().value_or(0) : 0));
                }
            }
            if (const auto* lines = entry.find("lines"); lines != nullptr && lines->as_array()) {
                for (const auto& l : *lines->as_array()) {
                    const auto* at = l.find("line_number");
                    const auto* count = l.find("count");
                    if (at == nullptr || !at->as_integer() || count == nullptr || !count->as_integer()) {
                        continue;
                    }
                    const auto line = static_cast<unsigned>(*at->as_integer());
                    const auto hits = static_cast<std::uint64_t>(*count->as_integer());
                    out.lines[line] += hits;
                    const auto* branches = l.find("branches");
                    if (branches == nullptr || branches->as_array() == nullptr) {
                        continue;
                    }
                    unsigned index = 0;
                    for (const auto& b : *branches->as_array()) {
                        // Exception edges are on nearly every call in C++: noise, as gcovr's
                        // --exclude-throw-branches says.
                        if (const auto* thrown = b.find("throw");
                            thrown != nullptr && thrown->as_bool().value_or(false)) {
                            continue;
                        }
                        const auto* taken = b.find("count");
                        // As lcov does: a branch on a line that never ran was never evaluated.
                        add_branch(out, {line, 0, index++},
                                   hits == 0 ? std::nullopt
                                             : std::optional{static_cast<std::uint64_t>(
                                                   taken != nullptr ? taken->as_integer().value_or(0) : 0)});
                    }
                }
            }
        }
    }
    return report;
}

Report filter(const Report& report, const std::function<bool(const path&)>& keep) {
    Report out;
    for (const auto& [name, file] : report.files) {
        if (keep(path{name})) {
            out.files.emplace(name, file);
        }
    }
    return out;
}

std::string to_lcov(const Report& report) {
    std::string out;
    for (const auto& [name, file] : report.files) {
        const auto t = totals(file);
        out += std::format("TN:\nSF:{}\n", name);
        std::vector<std::pair<unsigned, std::string>> functions;
        for (const auto& [fn, f] : file.functions) {
            functions.emplace_back(f.line, fn);
        }
        std::ranges::sort(functions);
        for (const auto& [line, fn] : functions) {
            out += std::format("FN:{},{}\n", line, fn);
        }
        for (const auto& [line, fn] : functions) {
            out += std::format("FNDA:{},{}\n", file.functions.find(fn)->second.count, fn);
        }
        out += std::format("FNF:{}\nFNH:{}\n", t.functions.total, t.functions.covered);
        for (const auto& [key, taken] : file.branches) {
            const auto& [line, block, branch] = key;
            out += std::format("BRDA:{},{},{},{}\n", line, block, branch, taken ? std::to_string(*taken) : "-");
        }
        out += std::format("BRF:{}\nBRH:{}\n", t.branches.total, t.branches.covered);
        for (const auto& [line, count] : file.lines) {
            out += std::format("DA:{},{}\n", line, count);
        }
        out += std::format("LF:{}\nLH:{}\nend_of_record\n", t.lines.total, t.lines.covered);
    }
    return out;
}

std::string to_cobertura(const Report& report, const path& root, std::string_view tool_version) {
    const auto all = totals(report);
    // Packages are directories relative to the root.
    std::map<std::string, std::vector<std::string>> packages;
    for (const auto& [name, file] : report.files) {
        const auto shown = path{display(name, root)};
        const auto dir = shown.parent_path().generic_string();
        packages[dir.empty() ? "." : dir].push_back(name);
    }
    std::string out = "<?xml version=\"1.0\" ?>\n"
                      "<!DOCTYPE coverage SYSTEM \"http://cobertura.sourceforge.net/xml/coverage-04.dtd\">\n";
    out += std::format("<coverage line-rate=\"{}\" branch-rate=\"{}\" lines-covered=\"{}\" lines-valid=\"{}\" "
                       "branches-covered=\"{}\" branches-valid=\"{}\" complexity=\"0\" version=\"cx {}\" "
                       "timestamp=\"0\">\n",
                       rate(all.lines), rate(all.branches), all.lines.covered, all.lines.total, all.branches.covered,
                       all.branches.total, xml_escape(tool_version));
    out += std::format("  <sources>\n    <source>{}</source>\n  </sources>\n  <packages>\n",
                       xml_escape(root.generic_string()));
    for (const auto& [package, names] : packages) {
        Report part;
        for (const auto& name : names) {
            part.files.emplace(name, report.files.find(name)->second);
        }
        const auto pt = totals(part);
        out += std::format("    <package name=\"{}\" line-rate=\"{}\" branch-rate=\"{}\" complexity=\"0\">\n"
                           "      <classes>\n",
                           xml_escape(package), rate(pt.lines), rate(pt.branches));
        for (const auto& name : names) {
            const auto& file = report.files.find(name)->second;
            const auto t = totals(file);
            const auto shown = display(name, root);
            out += std::format("        <class name=\"{}\" filename=\"{}\" line-rate=\"{}\" branch-rate=\"{}\" "
                               "complexity=\"0\">\n",
                               xml_escape(path{shown}.filename().string()), xml_escape(shown), rate(t.lines),
                               rate(t.branches));
            out += "          <methods>\n";
            std::vector<std::pair<unsigned, std::string>> functions;
            for (const auto& [fn, f] : file.functions) {
                functions.emplace_back(f.line, fn);
            }
            std::ranges::sort(functions);
            for (const auto& [line, fn] : functions) {
                const auto count = file.functions.find(fn)->second.count;
                out += std::format("            <method name=\"{}\" signature=\"\" line-rate=\"{}\" "
                                   "branch-rate=\"1.0000\" complexity=\"0\">\n"
                                   "              <lines>\n"
                                   "                <line number=\"{}\" hits=\"{}\"/>\n"
                                   "              </lines>\n"
                                   "            </method>\n",
                                   xml_escape(fn), count > 0 ? "1.0000" : "0.0000", line, count);
            }
            out += "          </methods>\n          <lines>\n";
            // Branches by line, for `condition-coverage`.
            std::map<unsigned, Counts> branches;
            for (const auto& [key, taken] : file.branches) {
                auto& c = branches[std::get<0>(key)];
                ++c.total;
                c.covered += taken.value_or(0) > 0 ? 1 : 0;
            }
            for (const auto& [line, count] : file.lines) {
                const auto b = branches.find(line);
                if (b == branches.end()) {
                    out += std::format("            <line number=\"{}\" hits=\"{}\" branch=\"false\"/>\n", line, count);
                    continue;
                }
                const auto& c = b->second;
                out += std::format("            <line number=\"{}\" hits=\"{}\" branch=\"true\" "
                                   "condition-coverage=\"{}% ({}/{})\"/>\n",
                                   line, count, c.covered * 100 / c.total, c.covered, c.total);
            }
            out += "          </lines>\n        </class>\n";
        }
        out += "      </classes>\n    </package>\n";
    }
    out += "  </packages>\n</coverage>\n";
    return out;
}

std::vector<std::string> summary(const Report& report, const path& root) {
    const auto all = totals(report);
    std::vector<std::string> out;
    out.push_back(std::format("lines {}  functions {}  branches {}", counts_text(all.lines), counts_text(all.functions),
                              counts_text(all.branches)));
    std::size_t width = 0;
    for (const auto& [name, file] : report.files) {
        width = std::max(width, display(name, root).size());
    }
    for (const auto& [name, file] : report.files) {
        const auto t = totals(file);
        out.push_back(std::format("{:<{}}  {:>6} ({}/{})", display(name, root), width, t.lines.percent(),
                                  t.lines.covered, t.lines.total));
    }
    return out;
}

Result<void> write_html(const Report& report, const path& root, const path& out_dir) {
    if (auto removed = fs::remove_all(out_dir); !removed) {
        return forward_error(removed);
    }
    const auto all = totals(report);
    std::string rows;
    std::set<std::string> used;
    for (const auto& [name, file] : report.files) {
        const auto shown = display(name, root);
        // One page per file, named after its path.
        std::string base;
        for (const char c : shown) {
            base += (c == '/' || c == '\\' || c == ':') ? '_' : c;
        }
        auto page_name = "files/" + base + ".html";
        for (int n = 2; !used.insert(page_name).second; ++n) {
            page_name = std::format("files/{}-{}.html", base, n);
        }
        const auto t = totals(file);
        rows += std::format("<tr><td><a href=\"{}\">{}</a></td><td class=\"num\">{}</td><td class=\"num\">{}</td>"
                            "<td class=\"num\">{}</td></tr>\n",
                            xml_escape(page_name), xml_escape(shown), counts_text(t.lines), counts_text(t.functions),
                            counts_text(t.branches));

        std::string lines;
        auto source = fs::read_file(path{name});
        if (!source) {
            lines = "<tr><td></td><td></td><td class=\"code\">(the source file could not be read)</td></tr>\n";
        } else {
            std::string_view text = *source;
            unsigned number = 0;
            while (!text.empty()) {
                ++number;
                const auto newline = text.find('\n');
                auto code = text.substr(0, newline);
                text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
                if (code.ends_with('\r')) {
                    code.remove_suffix(1);
                }
                const auto hit = file.lines.find(number);
                const auto kind = hit == file.lines.end() ? "none" : hit->second > 0 ? "hit" : "miss";
                lines += std::format("<tr class=\"{}\"><td class=\"line\">{}</td><td class=\"count num\">{}</td>"
                                     "<td class=\"code\">{}</td></tr>\n",
                                     kind, number, hit == file.lines.end() ? "" : std::to_string(hit->second),
                                     xml_escape(code));
            }
        }
        const auto body = std::format("<p><a href=\"../index.html\">All files</a></p>\n<h1>{}</h1>\n"
                                      "<p>Lines {} &middot; functions {} &middot; branches {}</p>\n"
                                      "<table class=\"source\">\n{}</table>\n",
                                      xml_escape(shown), counts_text(t.lines), counts_text(t.functions),
                                      counts_text(t.branches), lines);
        if (auto written = fs::write_file(out_dir / page_name, page(shown, body)); !written) {
            return written;
        }
    }
    const auto body = std::format("<h1>Coverage</h1>\n<p>Lines {} &middot; functions {} &middot; branches {}</p>\n"
                                  "<table>\n<tr><th>File</th><th>Lines</th><th>Functions</th><th>Branches</th></tr>\n"
                                  "{}</table>\n",
                                  counts_text(all.lines), counts_text(all.functions), counts_text(all.branches), rows);
    return fs::write_file(out_dir / "index.html", page("Coverage", body));
}

Result<BuildInfo> parse_build_info(std::string_view text) {
    BuildInfo info;
    bool has_backend = false;
    while (!text.empty()) {
        const auto newline = text.find('\n');
        auto line = text.substr(0, newline);
        text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
        if (line.ends_with('\r')) {
            line.remove_suffix(1); // CMake writes text files with CRLF on Windows
        }
        const auto eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const auto key = line.substr(0, eq);
        const auto value = line.substr(eq + 1);
        if (key == "backend") {
            if (value != "llvm" && value != "gcc") {
                return fail("unknown coverage back end `{}`", value);
            }
            info.backend = value == "llvm" ? Backend::Llvm : Backend::Gcc;
            has_backend = true;
        } else if (key == "compiler") {
            info.compiler = path{std::string{value}};
        } else if (key == "version") {
            info.version = std::string{value};
        }
    }
    if (!has_backend) {
        return fail("the coverage settings of the build name no back end");
    }
    return info;
}

Result<BuildInfo> read_build_info(const path& build_dir) {
    const auto file = build_dir / "cx-coverage.txt";
    if (!fs::exists(file)) {
        return fail("`{}` is not a coverage build (it has no `cx-coverage.txt`); build with `cx test --coverage`",
                    build_dir.string());
    }
    return fs::read_file(file).and_then([](const std::string& text) { return parse_build_info(text); });
}

Result<void> clear(const BuildInfo& info, const path& build_dir, const path& profiles_dir) {
    if (info.backend == Backend::Llvm) {
        return fs::remove_all(profiles_dir).and_then([&](std::uintmax_t) {
            return fs::create_directories(profiles_dir);
        });
    }
    return fs::list_files(build_dir, true).and_then([](const std::vector<path>& files) -> Result<void> {
        for (const auto& f : files) {
            if (f.extension() == ".gcda") {
                if (auto removed = fs::remove_file(f); !removed) {
                    return removed;
                }
            }
        }
        return {};
    });
}

std::string profile_pattern(const path& profiles_dir) { return (profiles_dir / "%p-%m.profraw").string(); }

void prefer_matching_tools(const BuildInfo& info) {
    const auto major = info.version.substr(0, info.version.find('.'));
    const auto dir = info.compiler.parent_path();
    std::vector<std::pair<provision::Tool, std::string>> tools;
    if (info.backend == Backend::Llvm) {
        tools = {{provision::Tool::LlvmProfdata, "llvm-profdata"}, {provision::Tool::LlvmCov, "llvm-cov"}};
    } else {
        tools = {{provision::Tool::Gcov, "gcov"}};
    }
#ifdef _WIN32
    constexpr std::string_view kExe = ".exe";
#else
    constexpr std::string_view kExe = "";
#endif
    for (const auto& [tool, name] : tools) {
        const auto versioned = major.empty() ? name : std::format("{}-{}", name, major);
        std::optional<path> found;
        for (const auto& candidate : {dir / (versioned + std::string{kExe}), dir / (name + std::string{kExe})}) {
            if (!dir.empty() && fs::is_regular_file(candidate)) {
                found = candidate;
                break;
            }
        }
        if (!found && !major.empty()) {
            found = process::find_program(versioned);
        }
#ifdef __APPLE__
        // Apple Clang's LLVM tools aren't in PATH (`/usr/bin/clang++` is an `xcrun` shim), but
        // `xcrun` finds the ones of the active developer directory, which match that Clang.
        if (!found && info.backend == Backend::Llvm && !process::find_program(name)) {
            auto xcrun = process::run({"xcrun", "--find", name}, {.capture_stdout = true, .silence_stderr = true});
            if (xcrun && xcrun->ok()) {
                auto text = xcrun->stdout_text;
                while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
                    text.pop_back();
                }
                if (!text.empty() && fs::is_regular_file(path{text})) {
                    found = path{text};
                }
            }
        }
#endif
        if (found) {
            provision::prefer(tool, {.program = *found, .version = info.version, .source = provision::Source::System});
        }
    }
}

Result<Report> collect(const BuildInfo& info, const path& build_dir, const path& profiles_dir,
                       const std::vector<path>& objects) {
    prefer_matching_tools(info);
    if (info.backend == Backend::Llvm) {
        auto raw = fs::list_files(profiles_dir, false);
        if (!raw) {
            return forward_error(raw);
        }
        std::erase_if(*raw, [](const path& p) { return p.extension() != ".profraw"; });
        if (raw->empty()) {
            return fail("no program wrote coverage data to `{}`", profiles_dir.string());
        }
        std::vector<path> programs;
        std::ranges::copy_if(objects, std::back_inserter(programs), [](const path& p) { return fs::exists(p); });
        if (programs.empty()) {
            return fail("there is no instrumented program to read the coverage mapping from");
        }
        auto profdata = provision::require(provision::Tool::LlvmProfdata);
        if (!profdata) {
            return forward_error(profdata);
        }
        const auto merged = profiles_dir / "merged.profdata";
        std::vector<std::string> merge{profdata->program.string(), "merge", "-sparse", "-o", merged.string()};
        for (const auto& f : *raw) {
            merge.push_back(f.string());
        }
        return process::run_checked(merge, {.stdout_to_stderr = true})
            .transform_error(context("`llvm-profdata merge` failed"))
            .and_then([&](const process::Output&) { return provision::require(provision::Tool::LlvmCov); })
            .and_then([&](const provision::Located& llvm_cov) {
                std::vector<std::string> args{llvm_cov.program.string(), "export",        "-format=lcov",
                                              "-instr-profile",          merged.string(), programs.front().string()};
                for (std::size_t i = 1; i < programs.size(); ++i) {
                    args.insert(args.end(), {"-object", programs[i].string()});
                }
                return process::run_checked(args, {.capture_stdout = true})
                    .transform_error(context("`llvm-cov export` failed"));
            })
            .and_then([](const process::Output& out) { return parse_lcov(out.stdout_text); });
    }
    auto files = fs::list_files(build_dir, true);
    if (!files) {
        return forward_error(files);
    }
    std::vector<path> data;
    std::ranges::copy_if(*files, std::back_inserter(data), [](const path& p) { return p.extension() == ".gcda"; });
    if (data.empty()) {
        return fail("no program wrote coverage data (`.gcda` files) into `{}`", build_dir.string());
    }
    std::ranges::sort(data);
    return provision::require(provision::Tool::Gcov).and_then([&](const provision::Located& gcov) -> Result<Report> {
        Report report;
        // A few hundred files per run keeps the command line short enough everywhere.
        constexpr std::size_t kBatch = 200;
        for (std::size_t start = 0; start < data.size(); start += kBatch) {
            std::vector<std::string> args{gcov.program.string(), "--json-format", "--stdout", "--branch-probabilities"};
            for (std::size_t i = start; i < std::min(data.size(), start + kBatch); ++i) {
                args.push_back(data[i].string());
            }
            auto out = process::run_checked(args, {.cwd = build_dir, .capture_stdout = true, .silence_stderr = true});
            if (!out) {
                return fail("`gcov` failed: {}", out.error().message());
            }
            auto part = parse_gcov_json(out->stdout_text);
            if (!part) {
                return forward_error(part);
            }
            report.merge(*part);
        }
        return report;
    });
}

} // namespace cx::coverage
