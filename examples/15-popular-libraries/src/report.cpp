#include <popular_libs/popular_libs.hpp>

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <nlohmann/json.hpp>
#include <spdlog/version.h>

#include <string>
#include <vector>

namespace popular_libs {

std::string build_report(std::string_view name) {
    nlohmann::json report;
    report["program"] = name;
    report["libraries"] = {
        {"fmt", fmt::format("{}.{}.{}", FMT_VERSION / 10000, FMT_VERSION / 100 % 100, FMT_VERSION % 100)},
        {"spdlog", fmt::format("{}.{}.{}", SPDLOG_VER_MAJOR, SPDLOG_VER_MINOR, SPDLOG_VER_PATCH)},
        {"nlohmann_json", fmt::format("{}.{}.{}", NLOHMANN_JSON_VERSION_MAJOR, NLOHMANN_JSON_VERSION_MINOR,
                                      NLOHMANN_JSON_VERSION_PATCH)},
    };
    if (const auto qt = qt_version()) {
        report["libraries"]["qt"] = *qt;
    }
    if (echo("ping")) {
        report["libraries"]["asio"] = "standalone";
    }
    return report.dump(2);
}

std::string summary(std::string_view report) {
    const auto parsed = nlohmann::json::parse(report);
    std::vector<std::string> names;
    for (const auto &[library, version] : parsed["libraries"].items()) {
        names.push_back(library);
    }
    return fmt::format("{} libraries: {}", names.size(), fmt::join(names, ", "));
}

} // namespace popular_libs
