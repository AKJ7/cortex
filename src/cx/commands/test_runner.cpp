/**
 * @file test_runner.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief `cx test` (roadmap 33): selecting tests, and reading ctest's progress lines.
 */
#include "cx/commands/test_runner.hpp"

#include "cx/buildsys/build_output.hpp"
#include "cx/cli/messages.hpp"
#include "cx/support/number.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::test_runner {

namespace {

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1);
    }
    return s;
}

bool is_digit(char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }

/// Skips `#?<digits>:` and the spaces around it; nullopt if it isn't there.
std::optional<std::string_view> after_number(std::string_view s, bool hash) {
    s = trim(s);
    if (hash) {
        if (!s.starts_with('#')) {
            return std::nullopt;
        }
        s.remove_prefix(1);
    }
    std::size_t digits = 0;
    while (digits < s.size() && is_digit(s[digits])) {
        ++digits;
    }
    if (digits == 0 || digits >= s.size() || s[digits] != ':') {
        return std::nullopt;
    }
    return trim(s.substr(digits + 1));
}

std::string_view first_word(std::string_view s) { return s.substr(0, s.find(' ')); }

/// The test's name in `core/parser`, or its stem inside a member.
std::string_view stem_of(std::string_view name) {
    const auto slash = name.find('/');
    return slash == std::string_view::npos ? name : name.substr(slash + 1);
}

std::string join(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) {
        out += (out.empty() ? "" : ", ") + item;
    }
    return out;
}

} // namespace

std::string escape_regex(std::string_view text) {
    std::string out;
    for (char c : text) {
        if (std::string_view{"^$.[]()*+?|\\"}.contains(c)) {
            out += '\\';
        }
        out += c;
    }
    return out;
}

std::string names_regex(const std::vector<std::string>& names) {
    std::string out = "^(";
    for (std::size_t i = 0; i < names.size(); ++i) {
        out += (i == 0 ? "" : "|") + escape_regex(names[i]);
    }
    return out + ")$";
}

std::vector<std::string> parse_list(std::string_view output) {
    std::vector<std::string> out;
    while (!output.empty()) {
        const auto end = output.find('\n');
        auto line = trim(output.substr(0, end));
        output = end == std::string_view::npos ? std::string_view{} : output.substr(end + 1);
        if (!line.starts_with("Test ")) {
            continue;
        }
        // The rest of the line is the name: test cases (roadmap 58) may have spaces in theirs.
        if (auto rest = after_number(line.substr(5), true); rest && !rest->empty()) {
            out.emplace_back(*rest);
        }
    }
    return out;
}

Result<std::vector<std::string>> select(const std::vector<std::string>& all, const Selection& selection) {
    std::vector<std::string> candidates;
    for (const auto& name : all) {
        if (!selection.member || name.starts_with(*selection.member + "/")) {
            candidates.push_back(name);
        }
    }
    // Inside a member, names are matched without the `<member>/`; elsewhere either
    // the whole name or the stem matches exactly.
    const auto exactly = [&](const std::string& name, std::string_view wanted) {
        return name == wanted || stem_of(name) == wanted;
    };
    // `--test <program>` also picks every case of a program whose cases are tests (roadmap 58).
    const auto picks = [&](const std::string& name, std::string_view wanted) {
        return exactly(name, wanted) || std::ranges::any_of(selection.programs, [&](const std::string& program) {
                   return (program == wanted || stem_of(program) == wanted) && name.starts_with(program + "/");
               });
    };
    const auto shown = [&](const std::string& name) {
        return std::string{selection.member ? stem_of(name) : std::string_view{name}};
    };
    std::vector<std::string> out;
    for (const auto& name : candidates) {
        if (selection.filter) {
            const bool hit =
                selection.exact ? exactly(name, *selection.filter) : shown(name).contains(*selection.filter);
            if (!hit) {
                continue;
            }
        }
        if (!selection.tests.empty() &&
            std::ranges::none_of(selection.tests, [&](const std::string& t) { return picks(name, t); })) {
            continue;
        }
        out.push_back(name);
    }
    std::vector<std::string> names;
    for (const auto& name : candidates) {
        names.push_back(shown(name));
    }
    const auto available = names.empty() ? std::string{"there are none"} : "tests: " + join(names);
    for (const auto& t : selection.tests) {
        if (std::ranges::none_of(candidates, [&](const std::string& name) { return picks(name, t); })) {
            return fail("no test program named `{}` ({})", t, available);
        }
    }
    if (out.empty() && selection.filter) {
        return fail("no test matches `{}` ({})", *selection.filter, available);
    }
    return out;
}

std::string_view to_string(Outcome outcome) {
    switch (outcome) {
    case Outcome::Passed: return "passed";
    case Outcome::Failed: return "failed";
    case Outcome::Timeout: return "timeout";
    case Outcome::NotRun: return "not-run";
    case Outcome::Skipped: return "skipped";
    }
    return "failed";
}

std::optional<Event> parse_line(std::string_view raw, const std::vector<std::string>& names) {
    const auto line = trim(raw);
    if (line.starts_with("Start ")) {
        auto rest = after_number(line.substr(6), false);
        if (!rest || rest->empty()) {
            return std::nullopt;
        }
        return Event{.kind = Event::Kind::Started, .name = std::string{*rest}};
    }
    // "<i>/<n> Test #<k>: <name> ....<status> <seconds> sec"
    std::size_t i = 0;
    while (i < line.size() && is_digit(line[i])) {
        ++i;
    }
    if (i == 0 || i >= line.size() || line[i] != '/') {
        return std::nullopt;
    }
    auto rest = line.substr(i + 1);
    i = 0;
    while (i < rest.size() && is_digit(rest[i])) {
        ++i;
    }
    rest = trim(rest.substr(i));
    if (i == 0 || !rest.starts_with("Test ")) {
        return std::nullopt;
    }
    auto after = after_number(rest.substr(5), true);
    if (!after || after->empty()) {
        return std::nullopt;
    }
    // The longest known name the text starts with (names may have spaces), else the first word.
    std::string_view name = first_word(*after);
    for (const auto& known : names) {
        if (known.size() > name.size() && after->starts_with(known) &&
            (after->size() == known.size() || (*after)[known.size()] == ' ')) {
            name = known;
        }
    }
    Event event{.kind = Event::Kind::Finished, .name = std::string{name}};
    auto status = after->substr(event.name.size());
    while (!status.empty() && (status.front() == ' ' || status.front() == '.' || status.front() == '*')) {
        status.remove_prefix(1);
    }
    // The duration is the last "<number> sec".
    if (status.ends_with(" sec")) {
        auto body = trim(status.substr(0, status.size() - 4));
        const auto space = body.rfind(' ');
        if (space != std::string_view::npos) {
            if (auto seconds = number::parse_double(body.substr(space + 1))) {
                event.duration = *seconds;
                body = trim(body.substr(0, space));
            }
        }
        status = body;
    }
    if (status.starts_with("Passed")) {
        event.outcome = Outcome::Passed;
    } else if (status.starts_with("Timeout")) {
        event.outcome = Outcome::Timeout;
    } else if (status.starts_with("Not Run")) {
        // A disabled test isn't a failure; one whose program is missing is.
        event.outcome = status.contains("Disabled") ? Outcome::Skipped : Outcome::NotRun;
    } else if (status.starts_with("Skipped")) {
        event.outcome = Outcome::Skipped;
    } else if (status.starts_with("Failed") || status.contains("Exception")) {
        event.outcome = Outcome::Failed;
        if (const auto colon = status.find(':'); colon != std::string_view::npos) {
            event.detail = std::string{trim(status.substr(colon + 1))};
        }
    } else {
        return std::nullopt;
    }
    return event;
}

std::string summary(const std::vector<Event>& finished, std::size_t selected) {
    std::vector<std::string> failed;
    std::vector<std::string> timed_out;
    std::size_t passed = 0;
    std::size_t skipped = 0;
    for (const auto& e : finished) {
        switch (e.outcome) {
        case Outcome::Passed: ++passed; break;
        case Outcome::Failed:
            failed.push_back(e.detail.empty() ? e.name : std::format("{}: {}", e.name, e.detail));
            break;
        case Outcome::Timeout: timed_out.push_back(e.name); break;
        case Outcome::NotRun: failed.push_back(std::format("{}: not run", e.name)); break;
        case Outcome::Skipped: ++skipped; break;
        }
    }
    std::vector<std::string> parts{std::format("{} passed", passed)};
    if (!failed.empty()) {
        parts.push_back(std::format("{} failed ({})", failed.size(), join(failed)));
    }
    if (!timed_out.empty()) {
        parts.push_back(std::format("{} timed out ({})", timed_out.size(), join(timed_out)));
    }
    if (skipped > 0) {
        parts.push_back(std::format("{} skipped", skipped));
    }
    const auto unstarted = selected > finished.size() ? selected - finished.size() : 0;
    if (unstarted > 0) {
        parts.push_back(std::format("{} not run", unstarted));
    }
    return join(parts);
}

json::Value message(const Event& event) {
    auto out = messages::message(event.kind == Event::Kind::Started ? "test-started" : "test-finished");
    out.set("name", event.name);
    if (event.kind == Event::Kind::Finished) {
        out.set("outcome", to_string(event.outcome));
        out.set("duration", event.duration);
    }
    return out;
}

std::vector<Event> Collector::feed(std::string_view chunk) {
    pending_ += chunk;
    std::vector<Event> out;
    std::size_t start = 0;
    for (auto end = pending_.find('\n'); end != std::string::npos; end = pending_.find('\n', start)) {
        auto events = handle(std::string_view{pending_}.substr(start, end - start));
        out.insert(out.end(), events.begin(), events.end());
        start = end + 1;
    }
    pending_.erase(0, start);
    return out;
}

std::vector<Event> Collector::finish() {
    auto out = handle(pending_);
    pending_.clear();
    return out;
}

std::vector<Event> Collector::handle(std::string_view line) {
    auto event = parse_line(strip_ansi(line), names_);
    if (!event) {
        return {};
    }
    if (event->kind == Event::Kind::Finished) {
        finished_.push_back(*event);
    }
    return {*event};
}

} // namespace cx::test_runner
