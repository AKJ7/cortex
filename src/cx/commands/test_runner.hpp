#pragma once

// `cx test` (roadmap 33). ctest still runs the tests; cx picks which ones (by listing
// them first with `ctest -N`), translates its own options into ctest's, and reads
// ctest's progress lines to report events and a final summary.

#include "cx/formats/json.hpp"
#include "cx/support/error.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cx::test_runner {

/// Escapes `text` for CMake's regular expressions (what `ctest -R` takes).
std::string escape_regex(std::string_view text);

/// The `--tests-regex` that matches exactly `names`.
std::string names_regex(const std::vector<std::string>& names);

/// The test names in `ctest -N` output ("  Test  #3: core/parser"), in ctest's order.
std::vector<std::string> parse_list(std::string_view output);

struct Selection {
    /// The positional FILTER: a substring of the name (with `exact`, the whole name).
    std::optional<std::string> filter = std::nullopt;
    bool exact = false;
    /// `--test NAME`: exactly these test programs.
    std::vector<std::string> tests = {};
    /// Inside a member of a workspace with several members: only its tests (named
    /// `<member>/<stem>`), matched by stem.
    std::optional<std::string> member = std::nullopt;
};

/// The tests of `all` that `selection` picks. A filter or `--test` that matches
/// nothing is an error that lists the tests there are.
Result<std::vector<std::string>> select(const std::vector<std::string>& all, const Selection& selection);

enum class Outcome { Passed, Failed, Timeout, NotRun, Skipped };

/// "passed", "failed", "timeout", "not-run", "skipped" (the JSON `outcome`).
std::string_view to_string(Outcome outcome);

/// A progress line of ctest: "    Start  3: core/parser" or
/// "1/14 Test  #3: core/parser ....   Passed    0.42 sec".
struct Event {
    enum class Kind { Started, Finished } kind = Kind::Started;
    std::string name;
    Outcome outcome = Outcome::Passed; // Finished only
    double duration = 0;               // seconds, Finished only
    std::string detail = {};           // "SegFault" in "***Exception: SegFault"
};

/// Parses one line of ctest's output (without the newline or ANSI escapes).
std::optional<Event> parse_line(std::string_view line);

/// "3 passed, 1 failed (core/parser), 1 timed out (net/http), 2 not run".
/// `selected` is how many tests were meant to run; the ones without a result
/// (ctest stopped at a failure) count as not run. A test ctest couldn't start
/// (`***Not Run`) is a failure.
std::string summary(const std::vector<Event>& finished, std::size_t selected);

/// {"reason":"test-started","name":...} / {"reason":"test-finished","name":...,"outcome":...,"duration":...}
json::Value message(const Event& event);

/// Collects ctest's output as it arrives: whole lines are parsed into events.
class Collector {
public:
    /// Feeds raw output; returns the events of the lines it completed.
    std::vector<Event> feed(std::string_view chunk);
    /// Handles a last line without a newline.
    std::vector<Event> finish();
    [[nodiscard]] const std::vector<Event>& finished() const { return finished_; }

private:
    std::vector<Event> handle(std::string_view line);

    std::string pending_;
    std::vector<Event> finished_;
};

} // namespace cx::test_runner
