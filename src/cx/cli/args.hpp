#pragma once

#include "cx/support/error.hpp"

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace cx::args {

struct Option {
    std::string long_name;  // without leading "--"
    char short_name = 0;    // 0 = none
    std::string value_name; // empty = boolean flag
    std::string help;
    bool repeatable = false;
    /// The value may be left out (`cx run --example`), as in Cargo: the option is then
    /// present with an empty value, so the command can list what's available.
    bool optional_value = false;
};

struct Positional {
    std::string name;
    std::string help;
    bool required = false;
};

struct Command {
    std::string name;
    std::string summary;
    std::vector<Positional> positionals;
    std::vector<Option> options;
    /// Arguments after `--` are passed through (e.g. to the program for `cx run`).
    std::optional<std::string> trailing_help;
};

class Matches {
  public:
    [[nodiscard]] bool flag(std::string_view name) const;
    [[nodiscard]] std::optional<std::string> value(std::string_view name) const;
    [[nodiscard]] std::vector<std::string> values(std::string_view name) const;
    [[nodiscard]] std::optional<std::string> positional(std::size_t index) const;
    [[nodiscard]] const std::vector<std::string> &trailing() const {
        return trailing_;
    }

  private:
    friend Result<Matches> parse(const Command &, std::span<const std::string>);
    std::map<std::string, std::vector<std::string>, std::less<>> values_;
    std::vector<std::string> positionals_;
    std::vector<std::string> trailing_;
};

/// Parses arguments (not including the command name).
Result<Matches> parse(const Command &command, std::span<const std::string> argv);

/// Renders `cx <command> --help`.
std::string help(const Command &command);

} // namespace cx::args
