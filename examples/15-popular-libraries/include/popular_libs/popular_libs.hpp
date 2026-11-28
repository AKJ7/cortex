#pragma once

#include <optional>
#include <string>
#include <string_view>

// Only standard types here: fmt, nlohmann/json, Asio and Qt stay private to the library.
namespace popular_libs {

/// A JSON document (nlohmann/json) about the library versions this program was built with.
std::string build_report(std::string_view name);

/// "<n> libraries, <names>", formatted with fmt.
std::string summary(std::string_view report);

/// The text sent to an Asio echo server on localhost and back, or nothing without the `net`
/// feature.
std::optional<std::string> echo(std::string_view text);

/// The version of Qt, or nothing without the `gui` feature.
std::optional<std::string> qt_version();

} // namespace popular_libs
