/**
 * @file bench.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief Benchmark baselines for `cx bench` (roadmap 57): reading results, saving and comparing them.
 */
#include "cx/commands/bench.hpp"

#include "cx/cli/messages.hpp"
#include "cx/support/number.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cx::bench {
namespace {

std::string lower(std::string_view text) {
    std::string out{text};
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

/// Google Benchmark's `time_unit` in nanoseconds.
std::optional<double> unit_factor(std::string_view unit) {
    if (unit == "ns") {
        return 1.0;
    }
    if (unit == "us") {
        return 1e3;
    }
    if (unit == "ms") {
        return 1e6;
    }
    if (unit == "s") {
        return 1e9;
    }
    return std::nullopt;
}

/// The index of `name` in `out`, adding an entry if it isn't there yet.
std::size_t slot(std::vector<Measurement>& out, const std::string& name) {
    const auto it = std::ranges::find(out, name, &Measurement::name);
    if (it != out.end()) {
        return static_cast<std::size_t>(it - out.begin());
    }
    out.push_back({.name = name});
    return out.size() - 1;
}

Result<std::vector<Measurement>> parse_google_benchmark(std::string_view text) {
    return json::parse(text).and_then([](const json::Value& doc) -> Result<std::vector<Measurement>> {
        const auto* list = doc.find("benchmarks");
        if (list == nullptr || list->as_array() == nullptr) {
            return fail("not Google Benchmark output: there is no `benchmarks` array");
        }
        struct Entry {
            std::optional<double> time;
            std::optional<double> mean;
            std::optional<double> stddev;
        };
        std::vector<Measurement> order; // names in first-seen order
        std::map<std::string, Entry> entries;
        for (const auto& item : *list->as_array()) {
            const auto* name = item.find("run_name") != nullptr ? item.find("run_name") : item.find("name");
            if (name == nullptr || name->as_string() == nullptr) {
                return fail("a Google Benchmark result has no `name`");
            }
            if (const auto* error = item.find("error_occurred"); error != nullptr && error->as_bool() == true) {
                continue;
            }
            const auto* time = item.find("real_time");
            const auto* unit = item.find("time_unit");
            const auto factor =
                unit_factor(unit != nullptr && unit->as_string() != nullptr ? *unit->as_string() : "ns");
            if (time == nullptr || !time->as_number() || !factor) {
                return fail("the Google Benchmark result `{}` has no `real_time` in a known `time_unit`",
                            *name->as_string());
            }
            const double ns = *time->as_number() * *factor;
            (void)slot(order, *name->as_string());
            auto& entry = entries[*name->as_string()];
            const auto* run_type = item.find("run_type");
            if (run_type != nullptr && run_type->as_string() != nullptr && *run_type->as_string() == "aggregate") {
                const auto* aggregate = item.find("aggregate_name");
                const std::string kind =
                    aggregate != nullptr && aggregate->as_string() != nullptr ? *aggregate->as_string() : "";
                if (kind == "mean") {
                    entry.mean = ns;
                } else if (kind == "stddev") {
                    entry.stddev = ns;
                }
            } else if (!entry.time) {
                entry.time = ns;
            }
        }
        std::vector<Measurement> out;
        for (const auto& m : order) {
            const auto& entry = entries[m.name];
            if (entry.mean) {
                out.push_back({.name = m.name, .nanoseconds = *entry.mean, .spread = entry.stddev});
            } else if (entry.time) {
                out.push_back({.name = m.name, .nanoseconds = *entry.time});
            }
        }
        return out;
    });
}

Result<std::vector<Measurement>> parse_nanobench(std::string_view text) {
    return json::parse(text).and_then([](const json::Value& doc) -> Result<std::vector<Measurement>> {
        const auto* list = doc.find("results");
        if (list == nullptr || list->as_array() == nullptr) {
            return fail("not nanobench's JSON template output: there is no `results` array");
        }
        std::vector<Measurement> out;
        for (const auto& item : *list->as_array()) {
            const auto* name = item.find("name");
            const auto* median = item.find("median(elapsed)");
            if (name == nullptr || name->as_string() == nullptr || median == nullptr || !median->as_number()) {
                return fail("a nanobench result has no `name` or `median(elapsed)`");
            }
            // Seconds per iteration; nanobench shows it per batch item, and so does cx.
            double batch = 1;
            if (const auto* b = item.find("batch"); b != nullptr && b->as_number() && *b->as_number() > 0) {
                batch = *b->as_number();
            }
            const double ns = *median->as_number() * 1e9 / batch;
            std::optional<double> spread;
            if (const auto* error = item.find("medianAbsolutePercentError(elapsed)");
                error != nullptr && error->as_number()) {
                spread = ns * *error->as_number();
            }
            out[slot(out, *name->as_string())] = {.name = *name->as_string(), .nanoseconds = ns, .spread = spread};
        }
        return out;
    });
}

std::string xml_unescape(std::string_view text) {
    static constexpr std::array<std::pair<std::string_view, char>, 5> kEntities{{
        {"&amp;", '&'},
        {"&lt;", '<'},
        {"&gt;", '>'},
        {"&quot;", '"'},
        {"&apos;", '\''},
    }};
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        bool replaced = false;
        if (text[i] == '&') {
            for (const auto& [entity, c] : kEntities) {
                if (text.substr(i).starts_with(entity)) {
                    out += c;
                    i += entity.size() - 1;
                    replaced = true;
                    break;
                }
            }
        }
        if (!replaced) {
            out += text[i];
        }
    }
    return out;
}

/// The value of `attribute` in the start tag `<element ...>` that begins `tag`.
std::optional<std::string> attribute(std::string_view tag, std::string_view name) {
    const auto end = tag.find('>');
    tag = tag.substr(0, end);
    const auto needle = std::format(" {}=\"", name);
    const auto at = tag.find(needle);
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    const auto start = at + needle.size();
    const auto close = tag.find('"', start);
    if (close == std::string_view::npos) {
        return std::nullopt;
    }
    return xml_unescape(tag.substr(start, close - start));
}

/// The number in `<element value="...">` inside `body`.
std::optional<double> value_of(std::string_view body, std::string_view element) {
    const auto at = body.find(std::format("<{} ", element));
    if (at == std::string_view::npos) {
        return std::nullopt;
    }
    const auto text = attribute(body.substr(at), "value");
    return text ? number::parse_double(*text) : std::nullopt;
}

Result<std::vector<Measurement>> parse_catch2(std::string_view text) {
    if (!text.contains("<Catch2TestRun") && !text.contains("<Catch ")) {
        return fail("not Catch2's XML reporter output: there is no `<Catch2TestRun>` element");
    }
    std::vector<Measurement> out;
    constexpr std::string_view kOpen = "<BenchmarkResults ";
    constexpr std::string_view kClose = "</BenchmarkResults>";
    for (auto at = text.find(kOpen); at != std::string_view::npos; at = text.find(kOpen, at + 1)) {
        const auto close = text.find(kClose, at);
        const auto body = text.substr(at, close == std::string_view::npos ? std::string_view::npos : close - at);
        const auto name = attribute(body, "name");
        if (!name) {
            return fail("a Catch2 `<BenchmarkResults>` has no `name`");
        }
        if (body.contains("<failed ")) {
            continue;
        }
        const auto mean = value_of(body, "mean");
        if (!mean) {
            return fail("the Catch2 benchmark `{}` has no `<mean value=...>`", *name);
        }
        // Catch2 writes every value in nanoseconds.
        out[slot(out, *name)] = {.name = *name, .nanoseconds = *mean, .spread = value_of(body, "standardDeviation")};
    }
    return out;
}

std::string pad(std::string_view text, std::size_t width, bool right) {
    // "µ" is two bytes but one column.
    std::size_t columns = 0;
    for (unsigned char c : text) {
        columns += (c & 0xC0) != 0x80 ? 1 : 0;
    }
    const std::string fill(columns < width ? width - columns : 0, ' ');
    return right ? fill + std::string{text} : std::string{text} + fill;
}

} // namespace

Result<Harness> parse_harness(std::string_view text) {
    if (text == "google-benchmark") {
        return Harness::GoogleBenchmark;
    }
    if (text == "nanobench") {
        return Harness::Nanobench;
    }
    if (text == "catch2") {
        return Harness::Catch2;
    }
    if (text == "none") {
        return Harness::None;
    }
    return fail("unknown bench harness \"{}\" (expected \"google-benchmark\", \"nanobench\", \"catch2\" or \"none\")",
                text);
}

std::string_view to_string(Harness harness) {
    switch (harness) {
    case Harness::None: return "none";
    case Harness::GoogleBenchmark: return "google-benchmark";
    case Harness::Nanobench: return "nanobench";
    case Harness::Catch2: return "catch2";
    }
    return "none";
}

std::optional<Harness> detect(const std::vector<std::string>& dependencies) {
    const auto has = [&](std::initializer_list<std::string_view> names) {
        return std::ranges::any_of(dependencies, [&](const std::string& d) {
            return std::ranges::contains(names, std::string_view{lower(d)});
        });
    };
    if (has({"benchmark", "google-benchmark", "googlebenchmark"})) {
        return Harness::GoogleBenchmark;
    }
    if (has({"nanobench"})) {
        return Harness::Nanobench;
    }
    if (has({"catch2"})) {
        return Harness::Catch2;
    }
    return std::nullopt;
}

std::vector<std::string> output_arguments(Harness harness, const std::filesystem::path& file) {
    switch (harness) {
    case Harness::GoogleBenchmark:
        return {std::format("--benchmark_out={}", file.string()), "--benchmark_out_format=json"};
    case Harness::Catch2:
        // The console reporter keeps the usual output; Catch2's JSON reporter has no benchmarks.
        return {"--reporter", "console", "--reporter", std::format("xml::out={}", file.string())};
    case Harness::Nanobench:
    case Harness::None: return {};
    }
    return {};
}

Result<std::vector<Measurement>> parse_results(Harness harness, std::string_view text) {
    switch (harness) {
    case Harness::GoogleBenchmark: return parse_google_benchmark(text);
    case Harness::Nanobench: return parse_nanobench(text);
    case Harness::Catch2: return parse_catch2(text);
    case Harness::None: break;
    }
    return fail("a bench with `harness = \"none\"` has no results to read");
}

std::string write_baseline(const std::vector<Measurement>& measurements) {
    json::Array list;
    for (const auto& m : measurements) {
        json::Value item = json::Object{};
        item.set("name", m.name);
        item.set("nanoseconds", m.nanoseconds);
        item.set("spread", m.spread ? json::Value{*m.spread} : json::Value{});
        list.push_back(std::move(item));
    }
    json::Value doc = json::Object{};
    doc.set("format", 1);
    doc.set("benchmarks", std::move(list));
    return doc.pretty() + "\n";
}

Result<std::vector<Measurement>> read_baseline(std::string_view text) {
    return json::parse(text).and_then([](const json::Value& doc) -> Result<std::vector<Measurement>> {
        const auto* format = doc.find("format");
        const auto* list = doc.find("benchmarks");
        if (format == nullptr || format->as_integer() != 1 || list == nullptr || list->as_array() == nullptr) {
            return fail("not a cx benchmark baseline (format 1); save it again with `cx bench --save-baseline`");
        }
        std::vector<Measurement> out;
        for (const auto& item : *list->as_array()) {
            const auto* name = item.find("name");
            const auto* ns = item.find("nanoseconds");
            if (name == nullptr || name->as_string() == nullptr || ns == nullptr || !ns->as_number()) {
                return fail("a baseline entry has no `name` or `nanoseconds`");
            }
            Measurement m{.name = *name->as_string(), .nanoseconds = *ns->as_number()};
            if (const auto* spread = item.find("spread"); spread != nullptr && spread->as_number()) {
                m.spread = *spread->as_number();
            }
            out.push_back(std::move(m));
        }
        return out;
    });
}

Result<void> check_baseline_name(std::string_view name) {
    const bool valid = !name.empty() && std::ranges::all_of(name, [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.';
    }) && name.find_first_not_of('.') != std::string_view::npos;
    if (!valid) {
        return fail("invalid baseline name `{}`: use letters, digits, `-`, `_` and `.`", name);
    }
    return {};
}

std::string_view to_string(Verdict verdict) {
    switch (verdict) {
    case Verdict::Faster: return "faster";
    case Verdict::Slower: return "slower";
    case Verdict::Noise: return "within-noise";
    case Verdict::Unchanged: return "unchanged";
    case Verdict::New: return "new";
    case Verdict::Missing: return "missing";
    }
    return "new";
}

std::vector<Row> compare(const std::vector<Measurement>& baseline, const std::vector<Measurement>& now) {
    std::vector<Row> rows;
    for (const auto& after : now) {
        Row row{.name = after.name, .after = after};
        const auto before = std::ranges::find(baseline, after.name, &Measurement::name);
        if (before != baseline.end()) {
            row.before = *before;
            const double diff = after.nanoseconds - before->nanoseconds;
            row.change = before->nanoseconds > 0 ? diff / before->nanoseconds : 0.0;
            const bool has_spread = before->spread || after.spread;
            const double spread = before->spread.value_or(0) + after.spread.value_or(0);
            if (diff == 0) {
                row.verdict = Verdict::Unchanged;
            } else if (has_spread && std::abs(diff) <= spread) {
                row.verdict = Verdict::Noise;
            } else {
                row.verdict = diff > 0 ? Verdict::Slower : Verdict::Faster;
            }
        }
        rows.push_back(std::move(row));
    }
    for (const auto& before : baseline) {
        if (!std::ranges::contains(now, before.name, &Measurement::name)) {
            rows.push_back({.name = before.name, .before = before, .verdict = Verdict::Missing});
        }
    }
    return rows;
}

Result<double> parse_threshold(std::string_view text) {
    auto number = text;
    if (number.ends_with('%')) {
        number.remove_suffix(1);
    }
    const auto value = number::parse_double(number);
    if (!value || *value <= 0) {
        return fail("invalid `--threshold` `{}`: give a positive percentage, such as `--threshold 3%`", text);
    }
    return *value / 100.0;
}

bool exceeds(const Row& row, double threshold) {
    return row.verdict == Verdict::Slower && row.change && *row.change > threshold;
}

std::string format_time(double nanoseconds) {
    static constexpr std::array<std::pair<double, std::string_view>, 4> kUnits{{
        {1e9, "s"},
        {1e6, "ms"},
        {1e3, "µs"},
        {1.0, "ns"},
    }};
    for (const auto& [factor, unit] : kUnits) {
        const double value = nanoseconds / factor;
        if (std::abs(value) >= 1.0 || factor == 1.0) {
            const auto magnitude = std::abs(value);
            const int decimals = magnitude >= 100 ? 0 : magnitude >= 10 ? 1 : 2;
            return std::format("{:.{}f} {}", value, decimals, unit);
        }
    }
    return std::format("{:.2f} ns", nanoseconds);
}

std::string format_change(double change) { return std::format("{:+.1f}%", change * 100.0); }

std::string table(std::string_view baseline, const std::vector<Row>& rows) {
    std::size_t width = std::string_view{"Benchmark"}.size();
    for (const auto& row : rows) {
        width = std::max(width, row.name.size());
    }
    const std::size_t column = std::max<std::size_t>(12, baseline.size() + 2);
    std::string out =
        pad("Benchmark", width + 2, false) + pad(baseline, column, false) + pad("now", 12, false) + "change\n";
    for (const auto& row : rows) {
        const auto before = row.before ? format_time(row.before->nanoseconds) : std::string{"-"};
        const auto after = row.after ? format_time(row.after->nanoseconds) : std::string{"-"};
        std::string change;
        switch (row.verdict) {
        case Verdict::Faster:
        case Verdict::Slower:
            change = pad(format_change(*row.change), 8, true) + "   " + std::string{to_string(row.verdict)};
            break;
        case Verdict::Noise: change = pad(format_change(*row.change), 8, true) + "   (within noise)"; break;
        case Verdict::Unchanged: change = pad(format_change(0), 8, true); break;
        case Verdict::New: change = "new"; break;
        case Verdict::Missing: change = "not run"; break;
        }
        out += pad(row.name, width + 2, false) + pad(before, column, false) + pad(after, 12, false) + change;
        while (out.ends_with(' ')) {
            out.pop_back();
        }
        out += '\n';
    }
    return out;
}

json::Value message(std::string_view bench, const Row& row, const std::optional<std::string>& baseline) {
    auto out = messages::message("bench-result");
    out.set("bench", bench);
    out.set("name", row.name);
    out.set("nanoseconds", row.after ? json::Value{row.after->nanoseconds} : json::Value{});
    out.set("spread", row.after && row.after->spread ? json::Value{*row.after->spread} : json::Value{});
    if (baseline) {
        out.set("baseline", *baseline);
        out.set("baseline_nanoseconds", row.before ? json::Value{row.before->nanoseconds} : json::Value{});
        out.set("change", row.change ? json::Value{*row.change} : json::Value{});
        out.set("verdict", to_string(row.verdict));
    }
    return out;
}

} // namespace cx::bench
