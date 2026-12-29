/**
 * @file timings.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Reading `.ninja_log` and `-ftime-trace` files, and writing the `--timings` report.
 */
#include "cx/buildsys/timings.hpp"

#include "cx/formats/json.hpp"
#include "cx/project/manifest.hpp"
#include "cx/support/fs.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <ranges>
#include <unordered_set>

namespace cx::timings {
namespace {

using std::filesystem::path;

std::vector<std::string_view> lines_of(std::string_view text) {
    std::vector<std::string_view> out;
    for (auto part : text | std::views::split('\n')) {
        std::string_view line{part.begin(), part.end()};
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (!line.empty()) {
            out.push_back(line);
        }
    }
    return out;
}

std::optional<std::int64_t> number(std::string_view text) {
    std::int64_t value = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

/** @brief `start<TAB>end<TAB>mtime<TAB>output<TAB>hash` (log versions 5 and later). */
std::optional<NinjaEntry> parse_line(std::string_view line) {
    if (line.starts_with('#')) {
        return std::nullopt;
    }
    std::vector<std::string_view> fields;
    for (auto part : line | std::views::split('\t')) {
        fields.emplace_back(part.begin(), part.end());
    }
    if (fields.size() < 4) {
        return std::nullopt;
    }
    const auto start = number(fields[0]);
    const auto end = number(fields[1]);
    if (!start || !end || *end < *start) {
        return std::nullopt;
    }
    return NinjaEntry{.start_ms = *start, .end_ms = *end, .output = std::string{fields[3]}};
}

/** @brief Whether an output is an object file (or a module interface), i.e. a compile. */
bool is_compile(std::string_view output) {
    for (std::string_view suffix : {".o", ".obj", ".pcm", ".ifc", ".gch", ".pch"}) {
        if (output.ends_with(suffix)) {
            return true;
        }
    }
    return false;
}

/** @brief `x/CMakeFiles/<target>.dir/...` (the Ninja backend: `obj/<target>.dir/...`) -> `<target>`. */
std::optional<std::string> target_of(std::string_view output) {
    // The first one: the object's path below it repeats the source's, which may contain anything.
    std::string_view kDir = "CMakeFiles/";
    auto at = output.find(kDir);
    if (at == std::string_view::npos && output.starts_with("obj/")) {
        kDir = "obj/";
        at = 0;
    }
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    const auto rest = output.substr(at + kDir.size());
    const auto end = rest.find(".dir/");
    if (end == std::string_view::npos) {
        return std::nullopt;
    }
    return std::string{rest.substr(0, end)};
}

/** @brief `.../libcx_fmt.a` -> `cx_fmt`; `.../hello.exe` -> `hello`. */
std::string file_stem(std::string_view output) {
    auto name = output.substr(output.find_last_of("/\\") == std::string_view::npos ? 0
                                                                                   : output.find_last_of("/\\") + 1);
    if (name.starts_with("lib")) {
        name.remove_prefix(3);
    }
    if (const auto dot = name.find('.'); dot != std::string_view::npos) {
        name = name.substr(0, dot);
    }
    return std::string{name};
}

std::string escape(std::string_view text) {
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

std::string seconds(double s) { return std::format("{:.2f}s", s); }

/** @brief A color per package, from a fixed palette in the order packages are listed. */
std::string_view color(std::size_t index) {
    static constexpr std::array<std::string_view, 8> kPalette{"#4e79a7", "#f28e2b", "#59a14f", "#e15759",
                                                              "#76b7b2", "#edc948", "#b07aa1", "#9c755f"};
    return kPalette[index % kPalette.size()];
}

/** @brief How many units ran at each moment: (time, count) where the count changes. */
std::vector<std::pair<double, int>> concurrency(const std::vector<Unit>& units) {
    std::vector<std::pair<double, int>> events;
    for (const auto& u : units) {
        events.emplace_back(u.start, 1);
        events.emplace_back(u.start + u.duration, -1);
    }
    // Ends before starts at the same moment, so back-to-back units don't count as overlapping.
    std::ranges::sort(events);
    std::vector<std::pair<double, int>> out;
    int busy = 0;
    for (const auto& [time, delta] : events) {
        busy += delta;
        if (!out.empty() && out.back().first == time) {
            out.back().second = busy;
        } else {
            out.emplace_back(time, busy);
        }
    }
    return out;
}

constexpr double kWidth = 1000;
constexpr double kLabel = 160;

/** @brief An x coordinate in the charts for a time. */
double x_of(double time, double total) { return kLabel + (total > 0 ? time / total : 0) * (kWidth - kLabel - 10); }

std::string axis(double total, double y) {
    std::string out;
    const double step = total <= 0 ? 1 : std::pow(10, std::floor(std::log10(total / 5 + 1e-9)));
    const double nice = total / step > 25 ? step * 5 : total / step > 10 ? step * 2 : step;
    for (double t = 0; t <= total + 1e-9; t += nice) {
        const double x = x_of(t, total);
        out += std::format(R"(<line x1="{0:.1f}" y1="0" x2="{0:.1f}" y2="{1:.1f}" class="grid"/>)"
                           R"(<text x="{0:.1f}" y="{2:.1f}" class="tick">{3}</text>)",
                           x, y, y + 14, std::format("{:g}s", std::round(t * 100) / 100));
        out += "\n";
    }
    return out;
}

std::string timeline(const Report& report, const std::vector<PackageTimes>& rows) {
    constexpr double kRow = 22;
    const double height = static_cast<double>(rows.size()) * kRow;
    const double total = std::max(report.total, 0.001);
    std::string out = std::format(R"(<svg viewBox="0 0 {} {}" class="chart">)", kWidth, height + 22);
    out += "\n" + axis(total, height);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const double y = static_cast<double>(i) * kRow;
        out += std::format(R"(<text x="0" y="{:.1f}" class="label">{}</text>)", y + 15, escape(rows[i].package));
        out += "\n";
        for (const auto& u : report.units) {
            if (u.package != rows[i].package) {
                continue;
            }
            const double x = x_of(u.start, total);
            const double w = std::max(1.0, x_of(u.start + u.duration, total) - x);
            out += std::format(R"(<rect x="{:.1f}" y="{:.1f}" width="{:.1f}" height="{}" fill="{}"{}>)"
                               R"(<title>{} ({})</title></rect>)",
                               x, y + 3, w, kRow - 6, color(i), u.compile ? "" : R"( class="link")", escape(u.output),
                               seconds(u.duration));
            out += "\n";
        }
    }
    return out + "</svg>\n";
}

std::string busy_chart(const Report& report) {
    constexpr double kHeight = 120;
    const auto steps = concurrency(report.units);
    int peak = static_cast<int>(report.jobs);
    for (const auto& [_, busy] : steps) {
        peak = std::max(peak, busy);
    }
    const double total = std::max(report.total, 0.001);
    const auto y_of = [&](int busy) { return kHeight - kHeight * busy / std::max(1, peak); };
    std::string points = std::format("{:.1f},{:.1f}", x_of(0, total), y_of(0));
    int last = 0;
    for (const auto& [time, busy] : steps) {
        const double x = x_of(time, total);
        points += std::format(" {:.1f},{:.1f} {:.1f},{:.1f}", x, y_of(last), x, y_of(busy));
        last = busy;
    }
    points += std::format(" {:.1f},{:.1f}", x_of(total, total), y_of(last));
    std::string out = std::format(R"(<svg viewBox="0 0 {} {}" class="chart">)", kWidth, kHeight + 22);
    out += "\n" + axis(total, kHeight);
    out += std::format(R"(<line x1="{:.1f}" y1="{:.1f}" x2="{:.1f}" y2="{:.1f}" class="jobs"/>)", x_of(0, total),
                       y_of(static_cast<int>(report.jobs)), x_of(total, total), y_of(static_cast<int>(report.jobs)));
    out += std::format(R"(<text x="0" y="{:.1f}" class="label">{} jobs</text>)",
                       y_of(static_cast<int>(report.jobs)) + 4, report.jobs);
    out += std::format("\n<polyline points=\"{}\" class=\"busy\"/>\n</svg>\n", points);
    return out;
}

constexpr std::string_view kStyle = R"(<style>
body { font: 14px/1.4 system-ui, sans-serif; margin: 2em auto; max-width: 1100px; padding: 0 1em; color: #222; }
h1 { font-size: 1.6em; } h2 { font-size: 1.2em; margin-top: 2em; }
table { border-collapse: collapse; } td, th { padding: 2px 12px 2px 0; text-align: left; }
td.n, th.n { text-align: right; font-variant-numeric: tabular-nums; }
code { font-size: 0.9em; }
.chart { width: 100%; height: auto; }
.label { font-size: 12px; } .tick { font-size: 10px; fill: #777; }
.grid { stroke: #ddd; stroke-width: 1; }
.link { opacity: 0.6; }
.busy { fill: none; stroke: #4e79a7; stroke-width: 1.5; }
.jobs { stroke: #e15759; stroke-dasharray: 4 3; }
.bar { display: inline-block; height: 10px; background: #4e79a7; }
@media (prefers-color-scheme: dark) {
  body { background: #1e1e1e; color: #ddd; } .tick { fill: #999; } .grid { stroke: #444; } text { fill: #ddd; }
}
</style>
)";

void trace_table(std::string& out, std::string_view heading, const std::vector<TraceItem>& items) {
    out += std::format("<h2>{}</h2>\n", heading);
    if (items.empty()) {
        out += "<p>None.</p>\n";
        return;
    }
    out += "<table>\n<tr><th class=\"n\">Time</th><th class=\"n\">Count</th><th>Name</th></tr>\n";
    for (const auto& item : items) {
        out += std::format("<tr><td class=\"n\">{}</td><td class=\"n\">{}</td><td><code>{}</code></td></tr>\n",
                           seconds(item.seconds), item.count, escape(item.name));
    }
    out += "</table>\n";
}

} // namespace

Result<Options> parse_options(std::string_view text) {
    if (text.empty() || text == "html") {
        return Options{};
    }
    if (text == "json") {
        return Options{.json = true, .trace = false};
    }
    if (text == "trace") {
        return Options{.json = false, .trace = true};
    }
    return fail("invalid value `{}` for `--timings` (expected `html`, `json` or `trace`)", text);
}

std::vector<NinjaEntry> new_entries(std::string_view before, std::string_view after) {
    std::unordered_set<std::string_view> old;
    for (const auto line : lines_of(before)) {
        old.insert(line);
    }
    std::vector<NinjaEntry> out;
    for (const auto line : lines_of(after)) {
        if (old.contains(line)) {
            continue;
        }
        if (auto entry = parse_line(line)) {
            out.push_back(std::move(*entry));
        }
    }
    return out;
}

std::string attribute(std::string_view output, const Attribution& attribution) {
    // A plain CMake dependency is built in `_deps/<name>/` (see cmake_gen.cpp).
    // Paths are relative to the build tree, so only its own `_deps/` counts.
    constexpr std::string_view kDeps = "_deps/";
    if (output.starts_with(kDeps)) {
        const auto rest = output.substr(kDeps.size());
        // The directory is the package's package_file_name(); names have no dots of their own.
        std::string name{rest.substr(0, rest.find('/'))};
        std::ranges::replace(name, '.', '/');
        return name;
    }
    const auto best = [&](std::string_view name) -> std::optional<std::string> {
        std::optional<std::string> found;
        std::size_t length = 0;
        for (const auto& [prefix, package] : attribution.targets) {
            const bool matches =
                name.starts_with(prefix) && (name.size() == prefix.size() || name[prefix.size()] == '_');
            if (matches && prefix.size() >= length) {
                found = package;
                length = prefix.size();
            }
        }
        return found;
    };
    if (const auto target = target_of(output)) {
        if (auto package = best(*target)) {
            return *package;
        }
        return "other";
    }
    const auto stem = file_stem(output);
    if (const auto it = attribution.files.find(stem); it != attribution.files.end()) {
        return it->second;
    }
    if (auto package = best(stem)) {
        return *package;
    }
    return "other";
}

Result<void> add_trace(std::string_view text, std::map<std::string, TraceItem>& headers,
                       std::map<std::string, TraceItem>& instantiations) {
    auto doc = json::parse(text);
    if (!doc) {
        return forward_error(doc);
    }
    const auto* events = doc->find("traceEvents");
    if (events == nullptr || events->as_array() == nullptr) {
        return fail("not a `-ftime-trace` file: it has no `traceEvents`");
    }
    const auto add = [](std::map<std::string, TraceItem>& totals, const std::string& name, std::int64_t micros) {
        auto& item = totals[name];
        item.name = name;
        item.seconds += static_cast<double>(micros) / 1e6;
        ++item.count;
    };
    // Newer Clangs write headers as async begin/end pairs ("ph": "b"/"e" with an "id"),
    // older ones as complete events with a "dur"; templates are always complete events.
    std::map<std::int64_t, std::vector<std::pair<std::string, std::int64_t>>> open;
    for (const auto& event : *events->as_array()) {
        const auto* name = event.find("name");
        if (name == nullptr || name->as_string() == nullptr) {
            continue;
        }
        const auto& kind = *name->as_string();
        const bool header = kind == "Source";
        if (!header && kind != "InstantiateClass" && kind != "InstantiateFunction") {
            continue;
        }
        const auto* phase = event.find("ph");
        const std::string ph = phase != nullptr && phase->as_string() != nullptr ? *phase->as_string() : "X";
        const auto* args = event.find("args");
        const auto* detail = args != nullptr ? args->find("detail") : nullptr;
        const auto* ts = event.find("ts");
        const auto* id = event.find("id");
        if (ph == "b" || ph == "e") {
            const auto time = ts != nullptr ? ts->as_integer() : std::nullopt;
            const auto key = id != nullptr ? id->as_integer() : std::nullopt;
            if (!time || !key) {
                continue;
            }
            auto& stack = open[*key];
            if (ph == "b" && detail != nullptr && detail->as_string() != nullptr) {
                stack.emplace_back(*detail->as_string(), *time);
            } else if (ph == "e" && !stack.empty()) {
                add(header ? headers : instantiations, stack.back().first, *time - stack.back().second);
                stack.pop_back();
            }
            continue;
        }
        const auto* dur = event.find("dur");
        const auto micros = dur != nullptr ? dur->as_integer() : std::nullopt;
        if (micros && detail != nullptr && detail->as_string() != nullptr) {
            add(header ? headers : instantiations, *detail->as_string(), *micros);
        }
    }
    return {};
}

std::vector<TraceItem> slowest(const std::map<std::string, TraceItem>& totals, std::size_t limit) {
    std::vector<TraceItem> out;
    for (const auto& [_, item] : totals) {
        out.push_back(item);
    }
    std::ranges::sort(out, [](const TraceItem& a, const TraceItem& b) {
        return a.seconds != b.seconds ? a.seconds > b.seconds : a.name < b.name;
    });
    if (out.size() > limit) {
        out.resize(limit);
    }
    return out;
}

std::vector<PackageTimes> packages(const Report& report) {
    std::map<std::string, PackageTimes> by_name;
    for (const auto& u : report.units) {
        auto [it, inserted] = by_name.try_emplace(u.package);
        auto& p = it->second;
        if (inserted) {
            p.package = u.package;
            p.start = u.start;
            p.end = u.start + u.duration;
        }
        ++p.units;
        p.duration += u.duration;
        p.start = std::min(p.start, u.start);
        p.end = std::max(p.end, u.start + u.duration);
    }
    std::vector<PackageTimes> out;
    for (auto& [_, p] : by_name) {
        out.push_back(std::move(p));
    }
    std::ranges::sort(out, [](const PackageTimes& a, const PackageTimes& b) {
        return a.duration != b.duration ? a.duration > b.duration : a.package < b.package;
    });
    return out;
}

std::string html(const Report& report, std::string_view title) {
    const auto rows = packages(report);
    std::string out = "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n";
    out += std::format("<title>cx build timings: {}</title>\n", escape(title));
    out += kStyle;
    out += "</head>\n<body>\n";
    out += std::format("<h1>cx build timings: {}</h1>\n", escape(title));
    std::size_t compiles = 0;
    for (const auto& u : report.units) {
        compiles += u.compile ? 1 : 0;
    }
    out += std::format("<p>Profile <code>{}</code>, {} jobs, {} in total; {} steps ({} compiles) in {} packages.</p>\n",
                       escape(report.profile), report.jobs, seconds(report.total), report.units.size(), compiles,
                       rows.size());
    if (!report.ninja) {
        out += "<p>The build tree isn't Ninja's, so only cx's phases are shown. Install Ninja and remove "
               "<code>target/</code> to see the compiles too.</p>\n";
    }

    out += "<h2>Phases</h2>\n<table>\n<tr><th>Phase</th><th class=\"n\">Start</th><th class=\"n\">Time</th>"
           "<th></th></tr>\n";
    for (const auto& p : report.phases) {
        const double share = report.total > 0 ? p.duration / report.total : 0;
        out += std::format("<tr><td>{}</td><td class=\"n\">{}</td><td class=\"n\">{}</td>"
                           "<td><span class=\"bar\" style=\"width:{:.0f}px\"></span></td></tr>\n",
                           escape(p.name), seconds(p.start), seconds(p.duration), share * 400);
    }
    out += "</table>\n";

    if (!report.units.empty()) {
        out += "<h2>Packages</h2>\n<table>\n<tr><th>Package</th><th class=\"n\">Steps</th>"
               "<th class=\"n\">Time (sum)</th><th class=\"n\">From</th><th class=\"n\">To</th></tr>\n";
        for (const auto& p : rows) {
            out += std::format("<tr><td>{}</td><td class=\"n\">{}</td><td class=\"n\">{}</td><td class=\"n\">{}</td>"
                               "<td class=\"n\">{}</td></tr>\n",
                               escape(p.package), p.units, seconds(p.duration), seconds(p.start), seconds(p.end));
        }
        out += "</table>\n";
        out += "<h2>Timeline</h2>\n<p>One row per package; links and custom steps are paler. Hover a bar for its "
               "output.</p>\n";
        out += timeline(report, rows);
        out += "<h2>Concurrency</h2>\n<p>How many steps ran at once; the dashed line is the number of jobs. Time "
               "below it is idle cores.</p>\n";
        out += busy_chart(report);

        auto sorted = report.units;
        std::ranges::sort(sorted, [](const Unit& a, const Unit& b) {
            return a.duration != b.duration ? a.duration > b.duration : a.output < b.output;
        });
        if (sorted.size() > 20) {
            sorted.resize(20);
        }
        out += "<h2>Slowest steps</h2>\n<table>\n<tr><th class=\"n\">Time</th><th>Package</th><th>Kind</th>"
               "<th>Output</th></tr>\n";
        for (const auto& u : sorted) {
            out += std::format("<tr><td class=\"n\">{}</td><td>{}</td><td>{}</td><td><code>{}</code></td></tr>\n",
                               seconds(u.duration), escape(u.package), u.compile ? "compile" : "link/other",
                               escape(u.output));
        }
        out += "</table>\n";
    }

    if (report.trace) {
        out += std::format("<h2>Time traces</h2>\n<p>Summed over {} <code>-ftime-trace</code> files of the root "
                           "package. A header's time includes the headers it includes.</p>\n",
                           report.trace->files);
        trace_table(out, "Headers", report.trace->headers);
        trace_table(out, "Template instantiations", report.trace->instantiations);
    }
    out += "</body>\n</html>\n";
    return out;
}

void Collector::phase(std::string name, Clock::time_point from, Clock::time_point to) {
    phases_.push_back({.name = std::move(name),
                       .start = std::chrono::duration<double>(from - start_).count(),
                       .duration = std::chrono::duration<double>(to - from).count()});
}

double Collector::now() const { return std::chrono::duration<double>(Clock::now() - start_).count(); }

void Collector::before_build(const path& build_dir) {
    const auto log = build_dir / ".ninja_log";
    log_before_ = fs::exists(log) ? fs::read_file(log).value_or("") : std::string{};
    build_offset_ = now();
}

void Collector::after_build(const path& build_dir) {
    const auto log = build_dir / ".ninja_log";
    if (!fs::exists(log)) {
        return;
    }
    ninja_ = true;
    const auto text = fs::read_file(log).value_or("");
    for (auto& entry : new_entries(log_before_, text)) {
        entries_.emplace_back(std::move(entry), build_offset_);
    }
}

std::vector<Unit> units(const Collector& collector, const Attribution& attribution) {
    std::vector<Unit> out;
    for (const auto& [entry, offset] : collector.entries()) {
        out.push_back({.package = attribute(entry.output, attribution),
                       .output = entry.output,
                       .start = offset + static_cast<double>(entry.start_ms) / 1000.0,
                       .duration = static_cast<double>(entry.end_ms - entry.start_ms) / 1000.0,
                       .compile = is_compile(entry.output)});
    }
    std::ranges::sort(out, [](const Unit& a, const Unit& b) {
        return a.start != b.start ? a.start < b.start : a.output < b.output;
    });
    return out;
}

path trace_file(const path& object) {
    auto out = object;
    out.replace_extension(".json");
    return out;
}

Result<path> write_report(const Report& report, std::string_view title, const path& target_dir) {
    const auto dir = target_dir / "cx-timings";
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const auto stamped = dir / std::format("cx-timing-{:%Y%m%dT%H%M%S}Z.html", now);
    const auto latest = dir / "cx-timing.html";
    const auto page = html(report, title);
    return fs::write_file(stamped, page).and_then([&] { return fs::write_file(latest, page); }).transform([&] {
        return latest;
    });
}

} // namespace cx::timings
