// The build script: cx compiles and runs it before building the package, in a clean environment
// (CX_OUT_DIR, CX_TARGET_OS, the CX_FEATURE_* variables, PATH, ...). <cx/build.h> writes what it
// reports to the result file cx reads.
#include <cx/build.h>

#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

int main() {
    std::vector<std::pair<std::string, std::string>> units;
    std::ifstream csv{"data/units.csv"};
    for (std::string line; std::getline(csv, line);) {
        const auto comma = line.find(',');
        if (line.empty() || line.starts_with('#') || comma == std::string::npos) {
            continue;
        }
        units.emplace_back(line.substr(0, comma), line.substr(comma + 1));
    }
    if (cx_feature("nautical")) {
        units.emplace_back("nmi", "1852");
        cx_add_define("CONVERT_NAUTICAL=1");
    }
    // NAME=METERS[,NAME=METERS...] from the environment: cx passes it because the script names it below.
    std::istringstream extra{cx_env("CONVERT_EXTRA_UNITS")};
    for (std::string item; std::getline(extra, item, ',');) {
        if (const auto eq = item.find('='); eq != std::string::npos) {
            units.emplace_back(item.substr(0, eq), item.substr(eq + 1));
        }
    }

    // A source file of the library, written only when it changes.
    std::string table = "#include <convert/convert.hpp>\n\nnamespace convert {\n\n"
                        "std::span<const Unit> units() {\n    static constexpr Unit table[] = {\n";
    for (const auto &[name, meters] : units) {
        table += std::format("        {{\"{}\", {}}},\n", name, meters);
    }
    table += "    };\n    return table;\n}\n\n} // namespace convert\n";
    cx_write_out("gen/units_table.cpp", table.c_str());
    cx_add_out_source("gen/units_table.cpp");

    // A header for the package and its users: the include directory is passed on.
    const auto header =
        std::format("#pragma once\n#define CONVERT_BUILT_FOR \"{}-{}\"\n#define CONVERT_UNIT_COUNT {}\n",
                    cx_target_os(), cx_target_arch(), units.size());
    cx_write_out("include/convert_build.h", header.c_str());
    cx_add_out_include_dir("include");

    // Run again only when these change (otherwise any file of the package would).
    cx_rerun_if_changed("data/units.csv");
    cx_rerun_if_env_changed("CONVERT_EXTRA_UNITS");
    return 0;
}
